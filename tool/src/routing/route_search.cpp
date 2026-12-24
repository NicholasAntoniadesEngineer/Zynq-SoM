#include "schgen/route_search.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
namespace {
constexpr NamedConstant ep_vip_min_span{"ep_vip_min_span", 2.0e6, "nm", "policy",
    "minimum square exposed-pad span on a reference plane net to place a 2x2 thermal and ground via-in-pad array"};
constexpr NamedConstant pair_via_reversal_penalty{"pair_via_reversal_penalty", 25000000, "nm", "policy",
    "equivalent track-length penalty added when a coupled differential pair enters a transition via heading in direction d on one layer and exits in direction -d on another layer, encouraging smooth forward or 90 degree continuation out of pair vias"};
constexpr NamedConstant single_via_reversal_penalty{"single_via_reversal_penalty", 2.0e6, "nm", "policy",
    "equivalent track-length penalty added when a single-ended track exits a transition via in the exact 180 degree opposite direction to its entry heading, avoiding broadside cross-layer via hairpins"};
constexpr NamedConstant pair_via_flip_extra_turns{"pair_via_flip_extra_turns", 2, "count", "policy",
    "additional octilinear turn units charged when a coupled pair flips lane chirality across a 90 degree transition via"};
constexpr NamedConstant bulk_loaded_min_track{"bulk_loaded_min_track", 300000, "nm", "policy",
    "minimum non-neck trunk width for a bulk power rail carrying at least feed_anchor_amps even under narrowest retry"};
constexpr NamedConstant pair_pierce_cache_cap{"pair_pierce_cache_cap", 131072, "entries", "policy",
    "maximum differential-pair via-group pierce verdicts retained in the thread-local spine arena"};
constexpr NamedConstant pierce_cache_cap{"pierce_cache_cap", 65536, "entries", "policy",
    "maximum single and gang via pierce verdicts retained in the thread-local flat arena"};
constexpr NamedConstant linear_gang_max{"linear_gang_max", 3, "vias", "policy",
    "largest via-gang count laid as a 1xN line with orthogonal Nx1 alternate so it aligns with power-pour flow"};
constexpr NamedConstant pour_blocker_site_cap{"pour_blocker_site_cap", 12, "sites", "policy",
    "maximum copper-clear PourGuard-rejected sites sampled for foreign piercing-via blockers during find_plane_drop"};
constexpr NamedConstant pour_blocker_site_spacing{"pour_blocker_site_spacing", 800000, "nm", "policy",
    "minimum distance between sampled PourGuard-rejected sites in find_plane_drop"};
constexpr NamedConstant deferred_pour_site_cap{"deferred_pour_site_cap", 8, "sites", "policy",
    "maximum PourGuard-rejected via sites retained for deferred blocker attribution on failed soft searches"};
constexpr NamedConstant gang_anchor_tol{"gang_anchor_tol", 1000, "nm", "geometry",
    "distance tolerance within which minimum-distance non-zero gang offsets are treated as tied when selecting a single anchor spoke"};
[[maybe_unused]] constexpr std::array route_search_local_registry{ep_vip_min_span, pair_via_reversal_penalty, single_via_reversal_penalty, pair_via_flip_extra_turns, bulk_loaded_min_track, pair_pierce_cache_cap, pierce_cache_cap, linear_gang_max, pour_blocker_site_cap, pour_blocker_site_spacing, deferred_pour_site_cap, gang_anchor_tol};
}

CongestionMap::CongestionMap(const Board& board, Nm pitch) : box(board.outline), cell(std::max<Nm>(1, pitch)), layers(board.rules.layers.size()) {
    columns = std::max<std::size_t>(1, static_cast<std::size_t>((box.x1 - box.x0 + cell - 1) / cell));
    rows = std::max<std::size_t>(1, static_cast<std::size_t>((box.y1 - box.y0 + cell - 1) / cell));
    track.assign(layers * rows * columns, 0);
    via.assign(rows * columns, 0);
}

float CongestionMap::track_at(std::size_t layer, Point at) const {
    if (columns == 0 || rows == 0 || layer >= layers) return 0;
    const std::size_t gx = static_cast<std::size_t>(std::clamp<Nm>((at.x - box.x0) / cell, 0, static_cast<Nm>(columns) - 1));
    const std::size_t gy = static_cast<std::size_t>(std::clamp<Nm>((at.y - box.y0) / cell, 0, static_cast<Nm>(rows) - 1));
    return track[(layer * rows + gy) * columns + gx];
}

float CongestionMap::via_at(Point at) const {
    if (columns == 0 || rows == 0) return 0;
    const std::size_t gx = static_cast<std::size_t>(std::clamp<Nm>((at.x - box.x0) / cell, 0, static_cast<Nm>(columns) - 1));
    const std::size_t gy = static_cast<std::size_t>(std::clamp<Nm>((at.y - box.y0) / cell, 0, static_cast<Nm>(rows) - 1));
    return via[gy * columns + gx];
}

void CongestionMap::bump_item(const Item& item, float delta, float cap) {
    if (columns == 0 || rows == 0 || delta <= 0) return;
    const auto cell_xy = [&](Point at) -> std::pair<std::size_t, std::size_t> {
        return {static_cast<std::size_t>(std::clamp<Nm>((at.x - box.x0) / cell, 0, static_cast<Nm>(columns) - 1)),
                static_cast<std::size_t>(std::clamp<Nm>((at.y - box.y0) / cell, 0, static_cast<Nm>(rows) - 1))};
    };
    if (item.kind == ItemKind::via) {
        const auto [gx, gy] = cell_xy(item.shape.core[0]);
        float& v = via[gy * columns + gx];
        v = std::min(cap, v + delta);
        for (std::size_t layer = item.first; layer <= item.last && layer < layers; ++layer) {
            float& t = track[(layer * rows + gy) * columns + gx];
            t = std::min(cap, t + delta);
        }
        return;
    }
    if (item.kind != ItemKind::track || item.first >= layers || item.shape.count == 0) return;
    const Point a = item.shape.core[0], b = item.shape.count > 1 ? item.shape.core[1] : a;
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(a, b) / static_cast<double>(std::max<Nm>(1, cell / 2))) + 1);
    std::size_t prev_gx = columns, prev_gy = rows;
    for (std::int64_t step = 0; step <= steps; ++step) {
        const Point at{a.x + (b.x - a.x) * step / steps, a.y + (b.y - a.y) * step / steps};
        const auto [gx, gy] = cell_xy(at);
        if (gx == prev_gx && gy == prev_gy) continue;
        prev_gx = gx;
        prev_gy = gy;
        float& t = track[(item.first * rows + gy) * columns + gx];
        t = std::min(cap, t + delta);
    }
}

namespace {

constexpr int directions = 8, undirected = 8;
constexpr std::array<int, directions> step_x{1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::array<int, directions> step_y{0, 1, 1, 1, 0, -1, -1, -1};
constexpr std::int64_t straight = 1000, diagonal = 1414;
constexpr int sharpest = 2;
constexpr std::int64_t greed_base = 100;
constexpr Nm neck_step = 1000, lane_cell = 1000000;
constexpr std::uint8_t flag_start = 1, flag_closed = 2;
constexpr std::uint8_t flag_jumped = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
constexpr std::uint8_t flag_drilled = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
constexpr std::uint8_t flag_flipped = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2));
constexpr std::uint8_t val_free = 1, val_soft = 2, val_tight_dam = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
constexpr std::uint8_t val_alt_tested = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
constexpr std::uint8_t val_alt_free = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2));
constexpr std::uint8_t val_alt_soft = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2 + 1));
constexpr std::uint8_t val_alt_tight_dam = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2 + 2));
constexpr std::uint8_t gate_goal = 1, gate_start = 2, gate_end = static_cast<std::uint8_t>(std::uint8_t{1} << 2);

bool large_pad_vip_clear(const World& world, const Item& drilled) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || !world.board().rules.pad_vias) return true;
    const Nm min_span = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm min_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    bool ok = true;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) return true;
        if (other.first < drilled.first || other.first > drilled.last) return true;
        const Box b = other.shape.bound();
        if (b.x1 - b.x0 < min_span || b.y1 - b.y0 < min_span) return true;
        if (!touching(drilled.shape, other.shape)) return true;
        if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) {
            ok = false;
            return false;
        }
        return true;
    });
    return ok;
}

Nm fab_track_floor(const Board& board, const NetClass& entry) {
    return std::max(board.rules.least_track, std::min(entry.track, static_cast<Nm>(constants::min_track_floor.value)));
}

bool is_wide_power_net(const Board& board, const SearchSetup& setup, int net) {
    if (!setup.sense.empty() || net == no_net || board.rules.classes.empty() || static_cast<std::size_t>(net) >= board.nets.size()) return false;
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm signal_track = board.rules.classes.front().track;
    return entry.pair_width == 0 && (entry.track > signal_track || net_entry.bulk || setup.min_track > signal_track);
}

Nm neck_floor_for(const Board& board, const SearchSetup& setup, int net, Nm pad_least) {
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Nm fab = fab_track_floor(board, entry);
    if (!is_wide_power_net(board, setup, net)) return fab;
    const Nm power = std::min({static_cast<Nm>(constants::min_power_neck.value), entry.track, pad_least});
    return std::max(fab, power);
}

struct FlatVisit {
    std::int64_t cost = 0;
    std::uint32_t parent = 0;
    std::uint32_t stamp = 0;
    std::uint64_t written = 0;
    std::uint8_t heading = static_cast<std::uint8_t>(undirected);
    std::uint8_t flags = 0;
};

struct FlatOpen {
    std::int64_t estimate = 0;
    std::uint64_t serial = 0;
    std::uint32_t slot = 0;
    std::uint32_t order = 0;
    std::size_t event = 0;
    bool operator>(const FlatOpen& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return serial != other.serial ? serial > other.serial : order > other.order;
    }
};

struct FlatPending {
    std::int64_t cost = 0;
    std::uint32_t slot = 0;
    std::uint64_t serial = 0;
    bool done = false;
};

struct PierceKey {
    std::size_t first = 0, last = 0, count = 1;
    Nm radius = 0, drill = 0, x = 0, y = 0;
    int plane_net = no_net;
    std::uint8_t orient = 0;
    bool operator==(const PierceKey& other) const {
        return first == other.first && last == other.last && count == other.count && radius == other.radius && drill == other.drill && x == other.x && y == other.y &&
               plane_net == other.plane_net && orient == other.orient;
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

struct FlatArena {
    std::uint32_t visit_stamp = 0, legal_stamp = 0, drill_stamp = 0, goal_stamp = 0, est_stamp = 0, under_stamp = 0, xtalk_stamp = 0, settle_stamp = 0;
    std::vector<FlatVisit> visits;
    std::vector<std::uint32_t> legal_gen, drill_gen, goal_gen, est_gen, under_gen, xtalk_gen, settle_gen;
    std::vector<std::uint8_t> legal_val, drill_val;
    std::vector<std::int64_t> est_val;
    std::vector<std::int32_t> under_val;
    std::vector<XtalkMask> xtalk_val;
    std::vector<FlatOpen> heap;
    std::vector<FlatPending> pending;
    std::vector<std::size_t> scratch, scratch2;
    std::vector<char> way_mask, corridor_mask;
    const World* pierce_world = nullptr;
    const Board* pierce_board = nullptr;
    const PlaneGrid* pierce_plane = nullptr;
    std::size_t pierce_hole_changes = 0;
    int pierce_net = no_net;
    std::unordered_map<PierceKey, bool, PierceHash> pierce_cache;
};

thread_local FlatArena flat_arena;

bool net_carries_plane(const Board& board, int net) {
    return net != no_net && std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
                                        [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
}

std::unordered_map<PierceKey, bool, PierceHash>& ensure_flat_pierce_cache(const World& world, int effective_net) {
    FlatArena& arena = flat_arena;
    const Board& board = world.board();
    const PlaneGrid* plane0 = board.rules.layers.empty() ? nullptr : world.plane(0);
    if (arena.pierce_world != &world || arena.pierce_board != &board || arena.pierce_plane != plane0 ||
        arena.pierce_hole_changes != world.hole_changes() || arena.pierce_net != effective_net) {
        arena.pierce_cache.clear();
        arena.pierce_world = &world;
        arena.pierce_board = &board;
        arena.pierce_plane = plane0;
        arena.pierce_hole_changes = world.hole_changes();
        arena.pierce_net = effective_net;
    }
    return arena.pierce_cache;
}

bool world_pierces_safely_cached(const World& world, const Item& probe, int effective_net, int probe_plane_net) {
    auto& cache = ensure_flat_pierce_cache(world, effective_net);
    const PierceKey key{probe.first, probe.last, 1, probe.shape.radius, probe.drill, probe.shape.core[0].x, probe.shape.core[0].y,
                        probe_plane_net, 0};
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    const bool ok = world.pierces_safely(probe);
    if (cache.size() < static_cast<std::size_t>(pierce_cache_cap.value)) cache.emplace(key, ok);
    return ok;
}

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
};

thread_local FlatSpineArena spine_arena;

std::uint32_t bump_buckets(std::uint32_t& stamp, std::vector<SpineBucket>& buckets, std::size_t needed) {
    if (buckets.size() < needed) buckets.resize(needed);
    if (++stamp == 0) {
        for (SpineBucket& entry : buckets) entry.stamp = 0;
        stamp = 1;
    }
    return stamp;
}

std::uint32_t bump_gen(std::uint32_t& stamp, std::vector<std::uint32_t>& gen, std::size_t needed) {
    if (gen.size() < needed) gen.resize(needed, 0);
    if (++stamp == 0) {
        std::fill(gen.begin(), gen.end(), 0);
        stamp = 1;
    }
    return stamp;
}

std::uint32_t bump_visits(std::uint32_t& stamp, std::vector<FlatVisit>& visits, std::size_t needed) {
    if (visits.size() < needed) visits.resize(needed);
    if (++stamp == 0) {
        for (FlatVisit& entry : visits) entry.stamp = 0;
        stamp = 1;
    }
    return stamp;
}

std::int64_t floor_div(Nm num, Nm den) {
    return num >= 0 ? num / den : (num - den + 1) / den;
}

template <typename T> void heap4_push(std::vector<T>& heap, const T& item) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::heap_arity.value);
    std::size_t i = heap.size();
    heap.push_back(item);
    while (i > 0) {
        const std::size_t p = (i - 1) / arity;
        if (!(heap[p] > item)) break;
        heap[i] = heap[p];
        i = p;
    }
    heap[i] = item;
}

template <typename T> T heap4_pop(std::vector<T>& heap) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::heap_arity.value);
    const T top = heap.front();
    const T last = heap.back();
    heap.pop_back();
    const std::size_t n = heap.size();
    if (n > 0) {
        std::size_t i = 0;
        for (;;) {
            const std::size_t first = i * arity + 1;
            if (first >= n) break;
            std::size_t best = first;
            const std::size_t end = std::min(n, first + arity);
            for (std::size_t c = first + 1; c < end; ++c)
                if (heap[best] > heap[c]) best = c;
            if (!(last > heap[best])) break;
            heap[i] = heap[best];
            i = best;
        }
        heap[i] = last;
    }
    return top;
}

struct SiteKey {
    Nm x = 0, y = 0;
    bool operator==(const SiteKey& other) const { return x == other.x && y == other.y; }
};

struct SiteKeyHash {
    std::size_t operator()(const SiteKey& key) const {
        return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(&key), sizeof(key)));
    }
};

const std::vector<std::pair<Nm, Nm>>& ring_offsets(Nm ring) {
    thread_local std::vector<std::vector<std::pair<Nm, Nm>>> cache;
    const std::size_t idx = static_cast<std::size_t>(ring);
    if (idx >= cache.size()) cache.resize(idx + 1);
    std::vector<std::pair<Nm, Nm>>& offsets = cache[idx];
    if (!offsets.empty()) return offsets;
    if (ring == 0) {
        offsets.emplace_back(0, 0);
        return offsets;
    }
    for (Nm across = -ring; across <= ring; ++across) {
        offsets.emplace_back(across, -ring);
        offsets.emplace_back(across, ring);
    }
    for (Nm down = -ring + 1; down <= ring - 1; ++down) {
        offsets.emplace_back(-ring, down);
        offsets.emplace_back(ring, down);
    }
    std::sort(offsets.begin(), offsets.end(), [](const std::pair<Nm, Nm>& a, const std::pair<Nm, Nm>& b) {
        const Nm da = a.first * a.first + a.second * a.second, db = b.first * b.first + b.second * b.second;
        return da != db ? da < db : a < b;
    });
    return offsets;
}

struct Cell {
    std::int64_t column = 0, row = 0;
    std::size_t layer = 0;
};

using Key = std::uint64_t;

Key cell_key(const Cell& cell) {
    const std::uint64_t bits = 26, mask = (std::uint64_t{1} << bits) - 1;
    return (static_cast<std::uint64_t>(cell.layer) << (bits + bits)) | ((static_cast<std::uint64_t>(cell.column) & mask) << bits) |
           (static_cast<std::uint64_t>(cell.row) & mask);
}

Key posed_key(const Cell& cell, int heading, int side) {
    return (cell_key(cell) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(heading)) * 2 + static_cast<std::uint64_t>(side > 0 ? 1 : 0);
}

Point beside(Point at, int heading, double by) {
    const double scale = heading % 2 == 0 ? 1.0 : 1.0 / std::sqrt(2.0);
    const std::size_t way = static_cast<std::size_t>(heading);
    return {at.x + static_cast<Nm>(std::llround(-static_cast<double>(step_y[way]) * scale * by)), at.y + static_cast<Nm>(std::llround(static_cast<double>(step_x[way]) * scale * by))};
}

Key state_key(const Cell& cell, int side, int turned) {
    const std::uint64_t sided = (cell_key(cell) << 2) | static_cast<std::uint64_t>(side == 0 ? 0 : side > 0 ? 1 : 2);
    return sided * static_cast<std::uint64_t>(2 * directions) + static_cast<std::uint64_t>(turned);
}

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

class Search {
public:
    Search(const World& world, const SearchSetup& setup, int net, bool guarded) : world_(world), setup_(setup), net_(net), board_(world.board()) {
        const Net& net_entry = board_.nets[static_cast<std::size_t>(net)];
        const NetClass& entry = board_.rules.classes[net_entry.net_class];
        const Nm base_track = std::max(fab_track_floor(board_, entry), !setup.sense.empty() && !board_.rules.classes.empty()
                                  ? std::min(entry.track, board_.rules.classes.front().track)
                                  : std::max({entry.track, net_entry.min_track, setup.min_track}));
        const Nm narrow_track = std::max({neck_floor_for(board_, setup_, net_, std::numeric_limits<Nm>::max()), net_entry.min_track, setup.min_track});
        const Nm narrow_half = (narrow_track + 1) / 2;
        fab_half_ = (fab_track_floor(board_, entry) + 1) / 2;
        half_ = (base_track + 1) / 2;
        if (setup.narrowest && setup.amps == 0.0 && setup.sense.empty() && is_wide_power_net(board_, setup_, net_) && narrow_half < half_)
            half_ = narrow_half;
        needs_.assign(board_.rules.layers.size(), 0);
        halves_.assign(board_.rules.layers.size(), half_);
        const Nm trunk_base = (setup.narrowest && is_wide_power_net(board_, setup_, net_)) ? std::min(base_track, narrow_track) : base_track;
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
            if (setup.amps <= 0 || !setup.sense.empty() || !board_.routable(net, layer)) continue;
            needs_[layer] = width_for(setup.amps, board_.rules.layers[layer].copper, layer > 0 && layer + 1 < board_.rules.layers.size());
            halves_[layer] = (std::max({trunk_base, needs_[layer], loaded_trunk_floor(layer)}) + 1) / 2;
        }
        clearance_ = entry.clearance;
        narrow_reach_ = std::max<Nm>(0, setup.neck - static_cast<Nm>(std::ceil(static_cast<double>(setup.pitch) * std::sqrt(2.0))));
        const ViaKind& kind = board_.rules.vias[entry.via];
        gang_via_half_ = kind.pad / 2;
        const bool bulk_gang = !setup.allow_single_bulk_via && net_entry.bulk && setup.sense.empty() &&
                               (setup.amps >= constants::power_redundant_via_amps.value || setup.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
        const std::size_t gang = std::max(setup.amps > 0 ? vias_for(setup.amps, kind.drill) : std::size_t{1},
                                          bulk_gang ? static_cast<std::size_t>(constants::bulk_rail_min_vias.value) : std::size_t{1});
        if (gang > 1) {
            const bool linear = gang <= static_cast<std::size_t>(linear_gang_max.value);
            const std::size_t columns = linear ? gang : static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang))));
            const std::size_t rows = linear ? std::size_t{1} : (gang + columns - 1) / columns;
            const double pitch = static_cast<double>(kind.drill + board_.rules.hole_spacing);
            Nm farthest = 0;
            for (std::size_t index = 0; index < gang; ++index) {
                const double across = (static_cast<double>(index % columns) - static_cast<double>(columns - 1) / 2) * pitch;
                const double down = (static_cast<double>(index / columns) - static_cast<double>(rows - 1) / 2) * pitch;
                gang_.push_back({static_cast<Nm>(std::llround(across)), static_cast<Nm>(std::llround(down))});
                farthest = std::max(farthest, static_cast<Nm>(std::ceil(std::hypot(across, down))));
            }
            if (columns != rows) {
                gang_alt_.reserve(gang_.size());
                for (const Point& offset : gang_) gang_alt_.push_back({offset.y, offset.x});
            }
            gang_reach_ = farthest + kind.pad / 2;
            gang_drill_ = 2 * farthest + kind.drill;
        }
        for (const std::size_t id : setup.shun)
            if (world_.present(id)) shunned_.push_back(id);
        bound_ = board_.nets[static_cast<std::size_t>(net)].bound;
        net_on_plane_ = std::any_of(board_.rules.layers.begin(), board_.rules.layers.end(),
                                    [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net_); });
        layer_has_split_.assign(board_.rules.layers.size(), 0);
        bool any_routable_layer_has_split = false;
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
            const std::optional<std::size_t> ref = board_.reference_of(layer);
            if (ref && (!board_.rules.layers[*ref].regions.empty() || !board_.rules.layers[*ref].voids.empty())) {
                layer_has_split_[layer] = 1;
                if (board_.routable(net_, layer)) any_routable_layer_has_split = true;
            }
        }
        soft_split_active_ = !bound_ && !net_on_plane_ && setup_.sense.empty() && any_routable_layer_has_split;
        const Nm reach = half_ + entry.clearance;
        sag_ = guarded ? setup.pitch * setup.pitch / (4 * std::max<Nm>(reach, 1)) + 1 : 0;
        greed_ = static_cast<std::int64_t>(setup.greed * static_cast<double>(greed_base));
        index_lanes();
        cross_ = static_cast<Nm>(constants::cross_length.value) * straight / setup.pitch;
        ride_ = static_cast<Nm>(constants::ride_length.value) * straight / setup.pitch;
        way_ = (setup.guide == nullptr || (setup.off_plane && net_on_plane_)) ? nullptr : setup.guide->way_of(net);
        turn_ = setup.turn * straight / setup.pitch;
        via_ = setup.via * straight / setup.pitch;
        single_via_rev_ = static_cast<std::int64_t>(std::llround(single_via_reversal_penalty.value)) * straight / setup.pitch;
        pad_dam_toll_ = static_cast<Nm>(constants::pad_dam_toll.value) * straight / setup.pitch;
        soft_split_cost_ = static_cast<Nm>(constants::soft_split_toll.value) * straight / setup.pitch;
        xtalk_active_ = setup.crosstalk && (world_.xtalk_flags(net) != 0 || !setup.sense.empty());
        const Nm width_now = 2 * half_;
        const Nm reach_cap = static_cast<Nm>(constants::xtalk_max_reach.value);
        xtalk_coplanar_ = std::min(reach_cap, half_ + static_cast<Nm>(std::llround(static_cast<double>(width_now) * constants::xtalk_coplanar_ratio.value)));
        xtalk_broadside_ = std::min(reach_cap, half_ + static_cast<Nm>(std::llround(static_cast<double>(width_now) * constants::xtalk_broadside_ratio.value)));
    }

    void neck_at(const Item& pad) {
        const Box bound = pad.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        const auto fits = [&](Nm width) {
            Item probe = own({ItemKind::track, net_, pad.first, pad.first, disc(centre, width / 2), 0, {}, 0});
            for (std::size_t layer = pad.first; layer <= pad.last; ++layer) {
                if (board_.rules.layers[layer].kind == LayerKind::plane) continue;
                probe.first = probe.last = layer;
                if (world_.clear_of(probe)) return true;
            }
            return false;
        };
        const Nm least = std::min(bound.x1 - bound.x0, bound.y1 - bound.y0);
        Nm neck_floor = neck_floor_for(board_, setup_, net_, least);
        if (is_wide_power_net(board_, setup_, net_) &&
            (setup_.amps >= constants::feed_anchor_amps.value ||
             setup_.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value))) {
            const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class];
            const Nm min_trunk = std::min(entry.track, static_cast<Nm>(bulk_loaded_min_track.value));
            neck_floor = std::max(neck_floor, std::min(least, min_trunk));
        }
        Nm narrow = std::max(board_.rules.least_track, neck_floor);
        if (!setup_.narrowest && !board_.rules.classes.empty() && least >= board_.rules.classes.front().track)
            narrow = std::max(narrow, board_.rules.classes.front().track);
        if (!setup_.narrowest && fits(2 * halves_[pad.first])) return;
        Nm wide = std::max(std::min(2 * halves_[pad.first], least), neck_floor);
        narrow = std::max(std::min(narrow, wide), neck_floor);
        if (setup_.narrowest) wide = narrow;
        if (wide >= 2 * halves_[pad.first] && fits(wide)) return;
        if (wide > narrow && !fits(wide)) {
            if (!fits(narrow)) wide = narrow;
            else {
                while (wide - narrow > neck_step) {
                    const Nm middle = narrow + (wide - narrow) / 2;
                    (fits(middle) ? narrow : wide) = middle;
                }
                wide = narrow;
            }
        }
        necks_.push_back({bound, (std::max(wide, narrow) + 1) / 2, least, pad.first, pad.last});
    }

    Nm loaded_trunk_floor(std::size_t layer) const {
        if (!is_wide_power_net(board_, setup_, net_) ||
            (setup_.amps < constants::feed_anchor_amps.value &&
             setup_.min_track < static_cast<Nm>(constants::bulk_rail_min_track.value)))
            return 0;
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class];
        return std::min(entry.track, std::max(needs_[layer], static_cast<Nm>(bulk_loaded_min_track.value)));
    }

    Nm floor_at(std::size_t layer, Nm least) const {
        Nm base = std::max(board_.rules.least_track, neck_floor_for(board_, setup_, net_, least));
        if (!setup_.narrowest && !board_.rules.classes.empty() && least >= board_.rules.classes.front().track)
            base = std::max(base, board_.rules.classes.front().track);
        const Nm req = std::max({needs_[layer], board_.nets[static_cast<std::size_t>(net_)].min_track, loaded_trunk_floor(layer)});
        return (std::max(base, std::min(req, least)) + 1) / 2;
    }

    bool shunned(const Item& probe) const {
        for (const std::size_t id : shunned_) {
            const Item& item = world_.item(id);
            const Nm gap = (item.net == net_ && !item.sense && setup_.sense.empty()) ? Nm{0} : clearance_;
            if (item.first <= probe.last && probe.first <= item.last && !apart(probe.shape, item.shape, gap)) return true;
        }
        return false;
    }

    void index_lanes() {
        lanes_.clear();
        const std::size_t layer_count = board_.rules.layers.size();
        lane_has_layer_.assign(layer_count, 0);
        lane_bounds_.assign(layer_count, Box{});
        for (std::size_t index = 0; index < setup_.lanes.size(); ++index) {
            const Lane& lane = setup_.lanes[index];
            if (lane.net == net_ || (partner_ != no_net && lane.net == partner_) || left(lane)) continue;
            if (lane.layer < layer_count) {
                if (!lane_has_layer_[lane.layer]) {
                    lane_has_layer_[lane.layer] = 1;
                    lane_bounds_[lane.layer] = lane.box;
                } else {
                    lane_bounds_[lane.layer] = layout::united(lane_bounds_[lane.layer], lane.box);
                }
            }
            const Nm extra = spine_half_ == 0 && halves_[lane.layer] > board_.rules.least_track / 2 ? halves_[lane.layer] - board_.rules.least_track / 2 : 0;
            const Box box = layout::grown(lane.box, extra);
            for (Nm column = box.x0 / lane_cell; column <= box.x1 / lane_cell; ++column)
                for (Nm row = box.y0 / lane_cell; row <= box.y1 / lane_cell; ++row) lanes_[cell_key({column, row, lane.layer})].push_back(index);
        }
    }

    Item own(Item item) const {
        if (setup_.sense.empty()) return item;
        item.sense = true;
        item.owner = setup_.sense;
        return item;
    }

    bool left(const Lane& lane) const {
        const Item probe{ItemKind::track, no_net, lane.layer, lane.layer, disc(lane.mouth, board_.rules.least_track / 2), 0, {}, 0};
        for (const std::size_t id : world_.conflicts(probe))
            if (id != lane.stub && world_.item(id).net == lane.net && world_.item(id).kind != ItemKind::pad) return true;
        return false;
    }

    void stay_flat() { flat_ = true; }

    void index_stubs(const std::vector<std::size_t>& sources) {
        stub_heading_at_.clear();
        std::unordered_set<Key> non_tip_cells;
        std::vector<std::size_t> track_ids;
        for (const std::size_t id : sources) {
            const Item& item = world_.item(id);
            if (item.kind == ItemKind::pad || item.kind == ItemKind::via) {
                for (const Cell& cell : cells_on(item)) non_tip_cells.insert(cell_key(cell));
            } else if (item.kind == ItemKind::track && item.shape.count >= 2 && item.shape.core[0] != item.shape.core[1] &&
                       board_.routable(net_, item.first)) {
                track_ids.push_back(id);
            }
        }
        if (track_ids.empty()) return;
        std::sort(track_ids.begin(), track_ids.end());
        track_ids.erase(std::unique(track_ids.begin(), track_ids.end()), track_ids.end());
        const auto endpoint_touches_other = [&](std::size_t self_id, std::size_t layer, Point tip) {
            bool touched = false;
            const Item probe{ItemKind::track, net_, layer, layer, disc(tip, 0), 0, {}, 0};
            world_.each_meeting(probe, [&](std::size_t oid) {
                if (oid == self_id) return true;
                const Item& other = world_.item(oid);
                if (other.net != net_ || other.kind == ItemKind::keepout) return true;
                if (other.first > layer || layer > other.last) return true;
                if (touching(other.shape, probe.shape)) {
                    touched = true;
                    return false;
                }
                return true;
            });
            return touched;
        };
        const auto cell_touches_other = [&](std::size_t self_id, const Cell& cell, bool any_track) {
            const Point at = point(cell);
            bool touched = false;
            const Item probe{ItemKind::track, net_, cell.layer, cell.layer, disc(at, 0), 0, {}, 0};
            world_.each_meeting(probe, [&](std::size_t oid) {
                if (oid == self_id) return true;
                const Item& other = world_.item(oid);
                if (other.net != net_ || other.kind == ItemKind::keepout) return true;
                if (!any_track && other.kind != ItemKind::pad && other.kind != ItemKind::via) return true;
                if (other.first > cell.layer || cell.layer > other.last) return true;
                if (touching(other.shape, probe.shape)) {
                    touched = true;
                    return false;
                }
                return true;
            });
            return touched;
        };
        const auto dist2 = [&](const Cell& cell, Point pt) -> __int128 {
            const Point at = point(cell);
            const __int128 dx = static_cast<__int128>(at.x) - pt.x;
            const __int128 dy = static_cast<__int128>(at.y) - pt.y;
            return dx * dx + dy * dy;
        };
        for (const std::size_t sid : track_ids) {
            const Item& stub = world_.item(sid);
            const std::vector<Cell> cells = cells_on(stub);
            if (cells.empty()) continue;
            const Nm max_reach = setup_.pitch + stub.shape.radius;
            const __int128 max_reach2 = static_cast<__int128>(max_reach) * max_reach;
            std::unordered_set<Key> tip_keys;
            for (std::size_t end = 0; end < 2; ++end) {
                const Point tip = stub.shape.core[end];
                const Point other = stub.shape.core[1 - end];
                const bool free_tip = !endpoint_touches_other(sid, stub.first, tip);
                const Nm dx = tip.x - other.x;
                const Nm dy = tip.y - other.y;
                __int128 min_d2 = std::numeric_limits<__int128>::max();
                for (const Cell& cell : cells)
                    if (cell.layer == stub.first) min_d2 = std::min(min_d2, dist2(cell, tip));
                if (min_d2 > max_reach2) continue;
                for (const Cell& cell : cells) {
                    if (cell.layer != stub.first || dist2(cell, tip) != min_d2) continue;
                    const Key key = cell_key(cell);
                    tip_keys.insert(key);
                    if (!free_tip || non_tip_cells.count(key) != 0 || cell_touches_other(sid, cell, true)) {
                        stub_heading_at_[key].ambiguous = true;
                        continue;
                    }
                    auto [it, fresh] = stub_heading_at_.try_emplace(key, StubDir{dx, dy, false, false});
                    if (!fresh && !it->second.ambiguous) {
                        const __int128 cross = static_cast<__int128>(it->second.dx) * dy - static_cast<__int128>(it->second.dy) * dx;
                        const __int128 dot = static_cast<__int128>(it->second.dx) * dx + static_cast<__int128>(it->second.dy) * dy;
                        if (it->second.interior || cross != 0 || dot <= 0) it->second.ambiguous = true;
                    }
                }
            }
            const Nm adx = stub.shape.core[1].x - stub.shape.core[0].x;
            const Nm ady = stub.shape.core[1].y - stub.shape.core[0].y;
            if (adx == 0 || ady == 0 || std::abs(adx) == std::abs(ady)) {
                for (const Cell& cell : cells) {
                    if (cell.layer != stub.first) continue;
                    const Key key = cell_key(cell);
                    if (tip_keys.count(key) != 0) continue;
                    if (non_tip_cells.count(key) != 0 || cell_touches_other(sid, cell, true)) {
                        stub_heading_at_[key].ambiguous = true;
                        continue;
                    }
                    auto [it, fresh] = stub_heading_at_.try_emplace(key, StubDir{adx, ady, true, false});
                    if (!fresh && !it->second.ambiguous) {
                        const __int128 cross = static_cast<__int128>(it->second.dx) * ady - static_cast<__int128>(it->second.dy) * adx;
                        if (!it->second.interior || cross != 0) it->second.ambiguous = true;
                    }
                }
            }
        }
    }

    bool stub_blocks_heading(const Cell& cell, int heading) const {
        if (stub_heading_at_.empty()) return false;
        const auto found = stub_heading_at_.find(cell_key(cell));
        if (found == stub_heading_at_.end() || found->second.ambiguous) return false;
        const __int128 sx = static_cast<__int128>(step_x[static_cast<std::size_t>(heading)]);
        const __int128 sy = static_cast<__int128>(step_y[static_cast<std::size_t>(heading)]);
        const __int128 dot = sx * found->second.dx + sy * found->second.dy;
        if (!found->second.interior) return dot < 0;
        const __int128 cross = sx * found->second.dy - sy * found->second.dx;
        return cross != 0 && dot != 0;
    }

    bool in_sight(int net, Point from, Point to, std::size_t layer) const {
        return world_.clear_of(Item{ItemKind::track, net, layer, layer, capsule(from, to, pair_half_), 0, {}, 0});
    }

    bool in_lane(const Item& drilled) const {
        if (lanes_.empty()) return false;
        const Box bound = drilled.shape.bound();
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            if (layer >= lane_has_layer_.size() || !lane_has_layer_[layer]) continue;
            const Box& lb = lane_bounds_[layer];
            if (bound.x1 < lb.x0 || bound.x0 > lb.x1 || bound.y1 < lb.y0 || bound.y0 > lb.y1) continue;
            for (Nm column = bound.x0 / lane_cell; column <= bound.x1 / lane_cell; ++column)
                for (Nm row = bound.y0 / lane_cell; row <= bound.y1 / lane_cell; ++row) {
                    const auto bucket = lanes_.find(cell_key({column, row, layer}));
                    if (bucket == lanes_.end()) continue;
                    for (const std::size_t index : bucket->second)
                        if (touching(drilled.shape, rectangle(setup_.lanes[index].box))) return true;
                }
        }
        return false;
    }

    void toll_ends(Point from, Point to) {
        tolled_ends_ = true;
        end_from_ = from;
        end_to_ = to;
    }

    void swing_within(Nm reach) { swing_ = reach; }

    void gate_headings(int start, int end, std::unordered_set<Key> starts, std::unordered_set<Key> ends) {
        start_heading_ = start;
        end_heading_ = end;
        gated_starts_ = std::move(starts);
        gated_ends_ = std::move(ends);
    }

    int turned_at(const Cell& cell, int heading) const {
        return swing_ > 0 && length_of(point(cell), end_to_) <= static_cast<double>(swing_) ? heading + 1 : 0;
    }

    std::int64_t end_toll(const Cell& cell, Point anchor) const {
        return tolled_ends_ ? 2 * static_cast<std::int64_t>(std::llround(length_of(point(cell), anchor))) * straight / setup_.pitch : 0;
    }

    void orient(Point near_axis, Point far_axis) {
        oriented_ = true;
        near_axis_ = near_axis;
        far_axis_ = far_axis;
    }

    static int facing(int heading, Point axis) {
        const Nm value = static_cast<Nm>(step_x[static_cast<std::size_t>(heading)]) * axis.y - static_cast<Nm>(step_y[static_cast<std::size_t>(heading)]) * axis.x;
        return value > 0 ? 1 : value < 0 ? -1 : 0;
    }

    void as_spine(const PairShape& shape) {
        turn_ *= static_cast<std::int64_t>(constants::pair_turn.value);
        via_ = static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * constants::pair_via_ratio.value));
        via_reversal_ = static_cast<std::int64_t>(std::llround(pair_via_reversal_penalty.value)) * straight / setup_.pitch;
        min_hop_cost_ = static_cast<Nm>(constants::pair_min_hop.value) * straight / setup_.pitch;
        partner_ = shape.partner;
        partner_on_plane_ = partner_ != no_net && std::any_of(board_.rules.layers.begin(), board_.rules.layers.end(),
                                                              [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(partner_); });
        spine_half_ = shape.half;
        spine_via_ = shape.via_half;
        spine_drill_ = shape.via_drill;
        spine_run_ = shape.via_run;
        const Nm pair_clear_gap = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].clearance;
        least_run_ = (2 * shape.half + pair_clear_gap + setup_.pitch - 1) / setup_.pitch;
        pair_offset_ = shape.offset;
        pair_half_ = shape.track_half;
        pair_apart_ = shape.via_apart;
        pair_sag_ = setup_.pitch * setup_.pitch / (2 * std::max<Nm>(shape.track_half, 1)) + 1;
        pair_keep_ = via(board_, net_, Point{0, 0}).shape.radius + shape.track_half + board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].clearance + pair_sag_;
        const Nm reach_cap = static_cast<Nm>(constants::xtalk_max_reach.value);
        xtalk_coplanar_ = std::min(reach_cap, spine_half_ + static_cast<Nm>(std::llround(static_cast<double>(2 * shape.track_half) * constants::xtalk_coplanar_ratio.value)));
        xtalk_broadside_ = std::min(reach_cap, spine_half_ + static_cast<Nm>(std::llround(static_cast<double>(2 * shape.track_half) * constants::xtalk_broadside_ratio.value)));
        index_lanes();
    }

    Nm half_at(const Cell& cell) const {
        if (spine_half_ > 0) return spine_half_;
        const Point at = point(cell);
        Nm half = halves_[cell.layer];
        const Nm loaded_floor = loaded_trunk_floor(cell.layer);
        const Nm loaded_half = (loaded_floor + 1) / 2;
        for (const Neck& neck : necks_) {
            if (cell.layer < neck.first || cell.layer > neck.last) continue;
            const Box& bound = neck.bound;
            const Nm dx = std::max<Nm>({bound.x0 - at.x, at.x - bound.x1, 0}), dy = std::max<Nm>({bound.y0 - at.y, at.y - bound.y1, 0});
            if (dx * dx + dy * dy <= narrow_reach_ * narrow_reach_) {
                Nm nh = std::max(neck.half, floor_at(cell.layer, neck.least));
                if (loaded_half > 0) {
                    if (dx > setup_.pitch || dy > setup_.pitch) nh = std::max(nh, loaded_half);
                    else nh = std::max(nh, (std::min(neck.least, loaded_floor) + 1) / 2);
                }
                half = std::min(half, nh);
            }
        }
        return std::max(half, fab_half_);
    }

    bool barred(const Cell& cell) const {
        const Nm half = half_at(cell);
        const Nm extra = spine_half_ == 0 && half > board_.rules.least_track / 2 ? half - board_.rules.least_track / 2 : 0;
        return barred_at(point(cell), cell.layer, extra);
    }

    bool barred_at(Point at, std::size_t layer, Nm extra = 0) const {
        if (lanes_.empty() || layer >= lane_has_layer_.size() || !lane_has_layer_[layer]) return false;
        const Box& lb = lane_bounds_[layer];
        if (at.x + extra < lb.x0 || at.x - extra > lb.x1 || at.y + extra < lb.y0 || at.y - extra > lb.y1) return false;
        const auto bucket = lanes_.find(cell_key({at.x / lane_cell, at.y / lane_cell, layer}));
        if (bucket == lanes_.end()) return false;
        for (const std::size_t index : bucket->second) {
            const Box& box = setup_.lanes[index].box;
            if (at.x + extra >= box.x0 && at.x - extra <= box.x1 && at.y + extra >= box.y0 && at.y - extra <= box.y1) return true;
        }
        return false;
    }

    Point point(const Cell& cell) const { return {board_.outline.x0 + cell.column * setup_.pitch, board_.outline.y0 + cell.row * setup_.pitch}; }

    std::vector<Cell> cells_on(const Item& item) const {
        std::vector<Cell> cells;
        const Box bound = item.shape.bound();
        const auto low = [&](Nm value, Nm origin) { return (value - origin + setup_.pitch - 1) / setup_.pitch; };
        const auto high = [&](Nm value, Nm origin) { return (value - origin) / setup_.pitch; };
        Shape spine = item.shape;
        if (item.kind == ItemKind::track) spine.radius = std::min(spine.radius, setup_.pitch / 2);
        for (int pass = 0; pass < 2; ++pass) {
            const Shape& reach = pass == 0 ? spine : item.shape;
            const bool strict_pad = pass == 0 && item.kind == ItemKind::pad;
            for (std::size_t layer = item.first; layer <= item.last; ++layer) {
                if (!board_.routable(net_, layer)) continue;
                for (std::int64_t column = low(bound.x0, board_.outline.x0); column <= high(bound.x1, board_.outline.x0); ++column)
                    for (std::int64_t row = low(bound.y0, board_.outline.y0); row <= high(bound.y1, board_.outline.y0); ++row) {
                        const Cell cell{column, row, layer};
                        const Point at = point(cell);
                        if (strict_pad && (at.x <= bound.x0 || at.x >= bound.x1 || at.y <= bound.y0 || at.y >= bound.y1)) continue;
                        if (touching(reach, disc(at, 0))) cells.push_back(cell);
                    }
            }
            if (!cells.empty()) break;
        }
        if (cells.empty()) {
            for (std::size_t layer = item.first; layer <= item.last; ++layer) {
                if (!board_.routable(net_, layer)) continue;
                for (std::int64_t column = floor_div(bound.x0 - board_.outline.x0, setup_.pitch); column <= floor_div(bound.x1 - board_.outline.x0, setup_.pitch) + 1; ++column)
                    for (std::int64_t row = floor_div(bound.y0 - board_.outline.y0, setup_.pitch); row <= floor_div(bound.y1 - board_.outline.y0, setup_.pitch) + 1; ++row) {
                        const Cell cell{column, row, layer};
                        if (!apart(item.shape, disc(point(cell), 0), half_at(cell) / 2)) cells.push_back(cell);
                    }
            }
        }
        return cells;
    }

    int under(const Cell& cell) {
        const Key key = cell_key(cell);
        const auto known = under_.find(key);
        if (known != under_.end()) return known->second;
        const int ground = world_.ground_under(cell.layer, point(cell));
        under_.emplace(key, ground);
        return ground;
    }

    bool parts(const Cell& from, const Cell& to) {
        const std::optional<std::size_t> ref = world_.ref_layer(to.layer);
        if (!ref || board_.rules.layers[*ref].regions.empty()) return false;
        const int before = under(from), after = under(to);
        if (before > 0 && after == 0) return !world_.gap_holds(to.layer, point(to), net_);
        if (before > 0 ? after != before : before < 0 && after < 0) return true;
        if (before > 0) {
            const Point p0 = point(from), p1 = point(to);
            const Nm pad = (spine_half_ > 0 && pair_offset_ > 0) ? (pair_offset_ + 1) : 0;
            const Box seg_box{std::min(p0.x, p1.x) - pad, std::min(p0.y, p1.y) - pad, std::max(p0.x, p1.x) + pad, std::max(p0.y, p1.y) + pad};
            if (world_.plane_box_uniform(to.layer, seg_box, before)) return false;
            const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
            const int middle = world_.ground_under(to.layer, mid);
            if (middle == 0 ? !world_.gap_holds(to.layer, mid, net_) : middle != before) return true;
            if (spine_half_ > 0 && pair_offset_ > 0) {
                const double span = length_of(p0, p1);
                if (span > 0) {
                    const Nm ox = static_cast<Nm>(std::llround(-static_cast<double>(p1.y - p0.y) / span * static_cast<double>(pair_offset_)));
                    const Nm oy = static_cast<Nm>(std::llround(static_cast<double>(p1.x - p0.x) / span * static_cast<double>(pair_offset_)));
                    for (const Point base : {mid, p1})
                        for (const Nm s : {Nm{-1}, Nm{1}}) {
                            const Point probe{base.x + s * ox, base.y + s * oy};
                            const int g = world_.ground_under(to.layer, probe);
                            if (g == 0 ? !world_.gap_holds(to.layer, probe, net_) : g != before) return true;
                        }
                }
            }
        }
        return false;
    }

    bool open_cell(const Cell& cell) {
        const Key key = cell_key(cell);
        const auto known = legal_.find(key);
        if (known != legal_.end()) return known->second;
        const Point at = point(cell);
        Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
        bool free = at.x >= window_.x0 && at.x <= window_.x1 && at.y >= window_.y0 && at.y <= window_.y1;
        if (free) {
            if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) free = false;
            else if (setup_.soft_from == 0) {
                std::size_t blocker = 0;
                if (!world_.first_conflict_ignoring(probe, partner_, &blocker)) {
                    if (shunned(probe)) free = false;
                } else {
                    blockers_.insert(blocker);
                    free = false;
                }
            } else {
                world_.conflicts_into(probe, flat_arena.scratch, partner_);
                free = flat_arena.scratch.empty();
                for (const std::size_t id : flat_arena.scratch) blockers_.insert(id);
                if (!free && soft(flat_arena.scratch)) {
                    free = true;
                    soft_[key] = flat_arena.scratch;
                }
                if (free && shunned(probe)) free = false;
            }
        }
        legal_.emplace(key, free);
        return free;
    }

    bool pair_clear(const Cell& cell, int heading, int side) {
        const Key key = posed_key(cell, heading, side);
        const auto known = paired_.find(key);
        if (known != paired_.end()) return known->second;
        const Point at = point(cell);
        bool clear = true;
        for (const int which : {1, -1}) {
            const double by = static_cast<double>(side * which) * static_cast<double>(pair_offset_);
            const Point centre = beside(at, heading, by);
            const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
            if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) clear = false;
        }
        paired_.emplace(key, clear);
        return clear;
    }

    bool corner_clear(const Cell& cell, int from, int to, int side) {
        const Key key = posed_key(cell, from, side) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(to);
        const auto known = cornered_.find(key);
        if (known != cornered_.end()) return known->second;
        const Point at = point(cell), origin{0, 0};
        const Point before = beside(origin, from, static_cast<double>(pair_offset_)), after = beside(origin, to, static_cast<double>(pair_offset_));
        const double reach = static_cast<double>(pair_offset_) * static_cast<double>(pair_offset_);
        const double scale = reach / (reach + static_cast<double>(before.x) * static_cast<double>(after.x) + static_cast<double>(before.y) * static_cast<double>(after.y));
        bool clear = true;
        for (const int which : {1, -1}) {
            const double by = static_cast<double>(side * which) * scale;
            const Point centre{at.x + static_cast<Nm>(std::llround(static_cast<double>(before.x + after.x) * by)), at.y + static_cast<Nm>(std::llround(static_cast<double>(before.y + after.y) * by))};
            const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
            if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) clear = false;
        }
        cornered_.emplace(key, clear);
        return clear;
    }

    bool clear_of_drills(const Cell& cell, int heading, int side, const Visit& from) const {
        const Point at = point(cell);
        const double reach = static_cast<double>(side) * static_cast<double>(pair_offset_);
        return length_of(beside(at, heading, reach), from.second_drill) >= static_cast<double>(pair_keep_) &&
               length_of(beside(at, heading, -reach), from.first_drill) >= static_cast<double>(pair_keep_);
    }

    bool bound_segment_clear(Point from, Point to, std::size_t layer) const {
        if (!bound_) return true;
        const std::optional<std::size_t> ref = world_.ref_layer(layer);
        if (!ref || board_.rules.layers[*ref].regions.empty()) return true;
        const int from_under = world_.ground_under(layer, from);
        if (from_under > 0) {
            const Box seg_box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
            if (world_.plane_box_uniform(layer, seg_box, from_under)) return true;
        }
        const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / static_cast<double>(setup_.pitch)) + 1);
        int before = from_under;
        for (std::int64_t step = 1; step <= steps; ++step) {
            const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
            const int here = world_.ground_under(layer, at);
            if (before > 0 && here == 0 ? !world_.gap_holds(layer, at, net_) : before > 0 ? here != before : before < 0 && here < 0) return false;
            before = here;
        }
        return true;
    }

    bool pair_drills(const Cell& hub, int heading, int side) {
        const Key key = posed_key({hub.column, hub.row, 0}, heading, side);
        const auto known = drilled_.find(key);
        if (known != drilled_.end()) return known->second;
        const Point at = point(hub);
        const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
        const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
        std::array<Item, 2> probes;
        bool open = true;
        for (std::size_t index = 0; index < probes.size(); ++index) {
            const int which = index == 0 ? 1 : -1;
            const double by = static_cast<double>(side * which) * static_cast<double>(pair_apart_) / 2;
            probes[index] = via(board_, which > 0 ? net_ : partner_, beside(at, heading, by));
            const Item& probe = probes[index];
            if (!within(probe.shape, board_.outline, board_.rules.edge_clearance) || in_lane(probe) || !world_.clear_of(probe) ||
                !world_.has_pad_mask_dam(probe, mask_dam, vip_inset) || !world_.via_connects_plane(probe)) {
                open = false;
                break;
            }
        }
        const bool clear = open && pair_pierces_safely_cached(probes[0], probes[1]);
        drilled_.emplace(key, clear);
        return clear;
    }

    bool soft(const std::vector<std::size_t>& found) const {
        return setup_.soft_from != 0 &&
               std::all_of(found.begin(), found.end(), [&](std::size_t id) { return id >= setup_.soft_from && !std::binary_search(setup_.firm.begin(), setup_.firm.end(), id); });
    }

    std::int64_t toll(const std::vector<std::size_t>& ids, const std::vector<std::size_t>* held) const {
        std::int64_t cost = 0;
        std::vector<int> entered;
        for (const std::size_t id : ids) {
            const int net = world_.item(id).net;
            if (std::find(entered.begin(), entered.end(), net) != entered.end()) continue;
            if (held != nullptr && std::any_of(held->begin(), held->end(), [&](std::size_t other) { return world_.item(other).net == net; })) continue;
            entered.push_back(net);
            const double factor = setup_.tolls != nullptr && net >= 0 && static_cast<std::size_t>(net) < setup_.tolls->size() ? (*setup_.tolls)[static_cast<std::size_t>(net)] : 1.0;
            cost += static_cast<std::int64_t>(static_cast<double>(cross_) * factor);
        }
        return cost;
    }

    std::int64_t crossing(const Cell& from, const Cell& cell) const {
        const auto found = soft_.find(cell_key(cell));
        if (found == soft_.end()) return 0;
        const auto before = soft_.find(cell_key(from));
        return ride_ + toll(found->second, before == soft_.end() ? nullptr : &before->second);
    }

    std::int64_t drilling(const Cell& cell, bool alt = false) const {
        const auto found = soft_drill_.find(cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}}));
        return found == soft_drill_.end() ? 0 : toll(found->second, nullptr);
    }

    std::int64_t stray(const Cell& cell, std::int64_t length) const {
        if (way_ == nullptr || setup_.guide->on(*way_, point(cell), cell.layer)) return 0;
        return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
    }

    std::int64_t hist_step(const Cell& cell, std::int64_t length) const {
        if (setup_.history == nullptr) return 0;
        const float h = setup_.history->track_at(cell.layer, point(cell));
        return h <= 0 ? 0 : static_cast<std::int64_t>(std::llround(static_cast<double>(length) * static_cast<double>(h) * constants::congestion_weight.value));
    }

    std::int64_t hist_via(const Cell& cell) const {
        if (setup_.history == nullptr) return 0;
        const float h = setup_.history->via_at(point(cell));
        return h <= 0 ? 0 : static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * static_cast<double>(h) * constants::congestion_via_weight.value));
    }

    std::int64_t ref_mismatch_toll(std::size_t from_layer, std::size_t to_layer, Point at) const {
        if ((!bound_ && spine_half_ == 0) || world_.ref_layer(from_layer) == world_.ref_layer(to_layer)) return 0;
        const int from_net = world_.ref_net_at(from_layer, at);
        const int to_net = world_.ref_net_at(to_layer, at);
        if (from_net != no_net && from_net == to_net) return 0;
        return static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * constants::ref_plane_mismatch_toll.value));
    }

    static std::int64_t xtalk_cost(XtalkMask mask, int heading, std::int64_t length) {
        if (mask.coplanar == 0 && mask.broadside == 0) return 0;
        const std::uint8_t bit = static_cast<std::uint8_t>(std::uint8_t{1} << (heading % (directions / 2)));
        std::int64_t cost = 0;
        if ((mask.coplanar & bit) != 0) cost += static_cast<std::int64_t>(std::llround(static_cast<double>(length) * constants::xtalk_coplanar_weight.value));
        if ((mask.broadside & bit) != 0) cost += static_cast<std::int64_t>(std::llround(static_cast<double>(length) * constants::xtalk_broadside_weight.value));
        return cost;
    }

    std::int64_t xtalk_step(const Cell& cell, int heading, std::int64_t length) {
        if (!xtalk_active_) return 0;
        const Key key = cell_key(cell);
        auto found = xtalk_.find(key);
        if (found == xtalk_.end()) found = xtalk_.emplace(key, world_.xtalk_axes(cell.layer, point(cell), net_, partner_, xtalk_coplanar_, xtalk_broadside_)).first;
        return xtalk_cost(found->second, heading, length);
    }


    Item drill_probe(const Cell& cell) const {
        Item probe = own(via(board_, net_, point(cell)));
        if (spine_via_ > 0) {
            probe.shape = disc(point(cell), spine_via_);
            probe.drill = spine_drill_;
        } else if (!gang_.empty()) {
            probe.shape = disc(point(cell), gang_reach_);
            probe.drill = gang_drill_;
        }
        return probe;
    }

    bool gang_shape_clear(std::size_t layer, const Shape& shape) const {
        const Item probe = own({ItemKind::track, net_, layer, layer, shape, 0, {}, 0});
        if (!within(probe.shape, board_.outline, board_.rules.edge_clearance) || shunned(probe)) return false;
        world_.conflicts_into(probe, flat_arena.scratch, partner_);
        return flat_arena.scratch.empty() || soft(flat_arena.scratch);
    }

    bool gang_side_clear(const Cell& side, bool alt = false) const {
        const std::vector<Point>& offsets = alt ? gang_alt_ : gang_;
        if (offsets.empty()) return true;
        const Nm vr = gang_via_half_;
        const Nm side_half = half_at(side);
        const Nm r = std::max(side_half, vr);
        const Point hub = point(side);
        if (r > side_half && !gang_shape_clear(side.layer, disc(hub, r))) return false;
        bool has_center = false;
        std::size_t uncovered = 0;
        double min_nz_dist = std::numeric_limits<double>::infinity();
        for (const Point& offset : offsets) {
            if (offset.x == 0 && offset.y == 0) {
                has_center = true;
                continue;
            }
            const double dist = length_of({0, 0}, offset);
            if (dist < min_nz_dist) min_nz_dist = dist;
            if (dist + static_cast<double>(vr) > static_cast<double>(r)) {
                ++uncovered;
                const Point target{hub.x + offset.x, hub.y + offset.y};
                if (!gang_shape_clear(side.layer, capsule(hub, target, r))) return false;
            }
        }
        if (uncovered == 0 && !has_center && std::isfinite(min_nz_dist)) {
            bool any_anchor = false;
            for (const Point& offset : offsets) {
                if (offset.x == 0 && offset.y == 0) continue;
                const double dist = length_of({0, 0}, offset);
                if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                const Point target{hub.x + offset.x, hub.y + offset.y};
                if (gang_shape_clear(side.layer, capsule(hub, target, r))) {
                    any_anchor = true;
                    break;
                }
            }
            if (!any_anchor) return false;
        }
        return true;
    }

    bool use_alt_gang(const Cell& from_cell, const Cell& to_cell) {
        if (!exact_gang() || gang_alt_.empty()) return false;
        if (gang_side_clear(from_cell, false) && gang_side_clear(to_cell, false) && via_fits(from_cell, false)) return false;
        return gang_side_clear(from_cell, true) && gang_side_clear(to_cell, true) && via_fits(from_cell, true);
    }

    void emit_gang(Path& path, const Cell& from_cell, const Cell& to_cell, std::optional<Point> prev_pt = std::nullopt, std::optional<Point> next_pt = std::nullopt) {
        const Point hub = point(to_cell);
        const std::vector<Point>& offsets = use_alt_gang(from_cell, to_cell) ? gang_alt_ : gang_;
        const Nm vr = gang_via_half_;
        const auto push_spoke = [&](std::size_t layer, Point target, Nm r) {
            const Item spoke = own({ItemKind::track, net_, layer, layer, capsule(hub, target, r), 0, {}, 0});
            if (setup_.soft_from != 0) {
                world_.conflicts_into(spoke, flat_arena.scratch, partner_);
                for (const std::size_t id : flat_arena.scratch)
                    if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
            }
            path.items.push_back(spoke);
            path.least_width = path.least_width == 0 ? 2 * r : std::min(path.least_width, 2 * r);
            path.length += length_of(hub, target);
        };
        const auto emit_side = [&](const Cell& side, std::optional<Point> adj_pt) {
            const Nm r = std::max(half_at(side), vr);
            bool has_center = false;
            std::size_t uncovered = 0;
            double min_nz_dist = std::numeric_limits<double>::infinity();
            for (const Point& offset : offsets) {
                if (offset.x == 0 && offset.y == 0) {
                    has_center = true;
                    continue;
                }
                const double dist = length_of({0, 0}, offset);
                if (dist < min_nz_dist) min_nz_dist = dist;
                if (dist + static_cast<double>(vr) > static_cast<double>(r)) {
                    ++uncovered;
                    push_spoke(side.layer, {hub.x + offset.x, hub.y + offset.y}, r);
                }
            }
            if (uncovered == 0 && (!has_center || (!adj_pt.has_value() && offsets.size() > 1)) && std::isfinite(min_nz_dist)) {
                std::optional<Point> best_clear;
                double best_clear_score = -std::numeric_limits<double>::infinity();
                std::optional<Point> best_any;
                double best_any_score = -std::numeric_limits<double>::infinity();
                for (const Point& offset : offsets) {
                    if (offset.x == 0 && offset.y == 0) continue;
                    const double dist = length_of({0, 0}, offset);
                    if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                    const Point target{hub.x + offset.x, hub.y + offset.y};
                    const double score = adj_pt
                        ? (static_cast<double>(offset.x) * static_cast<double>(hub.x - adj_pt->x) +
                           static_cast<double>(offset.y) * static_cast<double>(hub.y - adj_pt->y)) / dist
                        : 0.0;
                    if (!best_any || score > best_any_score) {
                        best_any = target;
                        best_any_score = score;
                    }
                    if (gang_shape_clear(side.layer, capsule(hub, target, r)) && (!best_clear || score > best_clear_score)) {
                        best_clear = target;
                        best_clear_score = score;
                    }
                }
                if (best_clear) push_spoke(side.layer, *best_clear, r);
                else if (best_any) push_spoke(side.layer, *best_any, r);
            }
        };
        emit_side(from_cell, prev_pt);
        emit_side(to_cell, next_pt);
        for (const Point& offset : offsets) path.items.push_back(own(via(board_, net_, {hub.x + offset.x, hub.y + offset.y})));
        path.vias += offsets.size() - 1;
    }

    bool exact_gang() const { return spine_via_ == 0 && !gang_.empty(); }

    const std::vector<Item>& gang_vias_at(Point hub, bool alt = false) const {
        std::vector<Item>& vias = alt ? gang_vias_scratch_alt_ : gang_vias_scratch_;
        const std::vector<Point>& offsets = alt ? gang_alt_ : gang_;
        vias.clear();
        for (const Point& offset : offsets) vias.push_back(own(via(board_, net_, {hub.x + offset.x, hub.y + offset.y})));
        return vias;
    }

    bool spurned_hub(Point hub, Nm radius) const {
        const Shape disc_at = disc(hub, radius);
        return std::any_of(setup_.spurned.begin(), setup_.spurned.end(), [&](Point spot) { return !apart(disc_at, disc(spot, radius), 2 * clearance_); });
    }

    bool off_plane_at(const Item& probe, Point center) const {
        for (std::size_t layer = probe.first; setup_.off_plane && layer <= probe.last; ++layer)
            if (board_.rules.layers[layer].meets(net_, center, probe.shape.radius + clearance_, world_.plane(layer))) return true;
        return false;
    }

    bool drill_room(const Cell& cell, const Item& probe) const {
        const Point center = point(cell);
        if (shunned(probe) || spurned_hub(center, probe.shape.radius) || off_plane_at(probe, center)) return false;
        return !in_lane(spine_via_ > 0 ? via(board_, net_, center) : probe);
    }

    bool gang_room(Point hub, const std::vector<Item>& vias) const {
        if (spurned_hub(hub, gang_reach_)) return false;
        for (const Item& v : vias) {
            if (shunned(v) || off_plane_at(v, v.shape.core[0]) || in_lane(v)) return false;
        }
        return true;
    }

    bool can_defer_via(const Cell& cell) const {
        const Item probe = drill_probe(cell);
        return within(probe.shape, board_.outline, board_.rules.edge_clearance) && world_.guard_quiet(probe);
    }

    bool gang_has_mask_dam(const std::vector<Item>& vias, Nm dam) const {
        const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
        for (const Item& v : vias)
            if (!world_.has_pad_mask_dam(v, dam, vip_inset)) return false;
        return true;
    }

    bool gang_large_pad_vip_ok(const std::vector<Item>& vias) const {
        for (const Item& v : vias)
            if (!large_pad_vip_clear(world_, v)) return false;
        return true;
    }

    void drill_conflicts_into(const Item& probe, std::vector<std::size_t>& found) const {
        world_.conflicts_into(probe, found, no_net);
        if (partner_ == no_net) return;
        found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_ && world_.item(id).kind != ItemKind::pad; }), found.end());
        Item mirrored = probe;
        mirrored.net = partner_;
        world_.conflicts_into(mirrored, flat_arena.scratch, no_net);
        for (const std::size_t id : flat_arena.scratch)
            if (world_.item(id).net == net_ && world_.item(id).kind == ItemKind::pad) found.push_back(id);
    }

    bool collect_gang_conflicts(const std::vector<Item>& vias, std::vector<std::size_t>& found) const {
        found.clear();
        for (const Item& v : vias) {
            drill_conflicts_into(v, flat_arena.scratch);
            for (const std::size_t id : flat_arena.scratch)
                if (std::find(found.begin(), found.end(), id) == found.end()) found.push_back(id);
            if (!flat_arena.scratch.empty() && !soft(flat_arena.scratch)) return true;
        }
        return false;
    }

    std::uint8_t evaluate_gang_orient(Point hub, bool alt, std::vector<std::size_t>& found) {
        const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
        const std::vector<Item>& vias = gang_vias_at(hub, alt);
        for (const Item& v : vias)
            if (!within(v.shape, board_.outline, board_.rules.edge_clearance)) return 0;
        if (!gang_room(hub, vias) || !gang_has_mask_dam(vias, mask_dam)) return 0;
        if (collect_gang_conflicts(vias, found)) {
            if (setup_.need_blockers) {
                if (spine_via_ > 0) {
                    for (const std::size_t id : found) blockers_.insert(id);
                } else if (std::any_of(found.begin(), found.end(), [&](std::size_t id) { return blockers_.count(id) == 0; })) {
                    deferred_via_blockers_.push_back({hub, {}, true, alt, found});
                }
            }
            return 0;
        }
        if (spine_via_ == 0 && !gang_pierces_safely_cached(hub, vias, alt)) return 0;
        for (const std::size_t id : found) blockers_.insert(id);
        const std::uint8_t dam_bit = gang_large_pad_vip_ok(vias) ? 0 : val_tight_dam;
        return static_cast<std::uint8_t>(val_free | (found.empty() ? 0 : val_soft) | dam_bit);
    }

    std::uint8_t evaluate_via_cell(const Cell& cell, std::vector<std::size_t>& found) {
        const Point hub = point(cell);
        const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
        if (exact_gang()) return evaluate_gang_orient(hub, false, found);
        const Item probe = drill_probe(cell);
        if (!within(probe.shape, board_.outline, board_.rules.edge_clearance) || !drill_room(cell, probe)) return 0;
        const Item single = via(board_, net_, hub);
        const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
        if (!world_.has_pad_mask_dam(single, mask_dam, vip_inset)) return 0;
        drill_conflicts_into(probe, found);
        if (!found.empty() && !soft(found)) {
            if (setup_.need_blockers) {
                if (spine_via_ > 0) {
                    for (const std::size_t id : found) blockers_.insert(id);
                } else if (std::any_of(found.begin(), found.end(), [&](std::size_t id) { return blockers_.count(id) == 0; })) {
                    deferred_via_blockers_.push_back({hub, probe, false, false, found});
                }
            }
            return 0;
        }
        if (spine_via_ == 0 && !pierces_safely_cached(probe)) {
            if (setup_.need_blockers && setup_.soft_from > 0 && found.empty() &&
                deferred_pour_sites_.size() < static_cast<std::size_t>(deferred_pour_site_cap.value) &&
                std::none_of(deferred_pour_sites_.begin(), deferred_pour_sites_.end(), [&](const Item& prev) {
                    return length_of(prev.shape.core[0], probe.shape.core[0]) < pour_blocker_site_spacing.value;
                })) {
                deferred_pour_sites_.push_back(probe);
            }
            return 0;
        }
        for (const std::size_t id : found) blockers_.insert(id);
        const std::uint8_t dam_bit = (spine_via_ > 0 || large_pad_vip_clear(world_, single)) ? 0 : val_tight_dam;
        return static_cast<std::uint8_t>(val_free | (found.empty() ? 0 : val_soft) | dam_bit);
    }

    bool note_via_probe(const Cell& cell, std::vector<std::size_t>& found, bool& clashes, const std::vector<Item>*& vias, Item& probe, bool& alt) const {
        const Point hub = point(cell);
        alt = false;
        if (exact_gang()) {
            const std::vector<Item>& primary_vias = gang_vias_at(hub, false);
            vias = &primary_vias;
            const bool primary_room = gang_room(hub, primary_vias);
            if (primary_room) {
                clashes = collect_gang_conflicts(primary_vias, found);
                if (!clashes) return true;
            }
            if (!gang_alt_.empty()) {
                const std::vector<Item>& alt_vias = gang_vias_at(hub, true);
                if (gang_room(hub, alt_vias)) {
                    std::vector<std::size_t> alt_found;
                    const bool alt_clashes = collect_gang_conflicts(alt_vias, alt_found);
                    if (!primary_room || !alt_clashes) {
                        vias = &alt_vias;
                        found = std::move(alt_found);
                        clashes = alt_clashes;
                        alt = true;
                        return true;
                    }
                }
            }
            return primary_room;
        }
        probe = drill_probe(cell);
        if (!drill_room(cell, probe)) return false;
        drill_conflicts_into(probe, found);
        clashes = !found.empty() && !soft(found);
        return true;
    }

    bool via_fits(const Cell& cell, bool alt = false) {
        if (alt && (!exact_gang() || gang_alt_.empty())) return false;
        const Key key = cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}});
        const auto known = drill_.find(key);
        if (known != drill_.end()) return (known->second & val_free) != 0;
        std::vector<std::size_t> found;
        const std::uint8_t val = alt ? evaluate_gang_orient(point(cell), true, found) : evaluate_via_cell(cell, found);
        if ((val & val_soft) != 0) soft_drill_[key] = std::move(found);
        drill_.emplace(key, val);
        return (val & val_free) != 0;
    }

    std::int64_t dam_toll(const Cell& cell, bool alt = false) const {
        const auto found = drill_.find(cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}}));
        return found != drill_.end() && (found->second & val_tight_dam) != 0 ? pad_dam_toll_ : 0;
    }

    std::optional<std::pair<std::size_t, std::size_t>> span() const {
        const ViaKind& kind = board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].via];
        return std::make_pair(kind.first, kind.last);
    }

    template <typename Goal, typename Estimate>
    std::optional<Path> run(const std::vector<Cell>& starts, const Goal& goal, const Estimate& estimate) {
        std::priority_queue<Open, std::vector<Open>, std::greater<Open>> open;
        std::uint64_t serial = 0;
        std::vector<Cell> sound;
        for (const Cell& cell : starts)
            if (open_cell(cell)) sound.push_back(cell);
        for (const Cell& cell : sound.empty() ? starts : sound) {
            const Key key = state_key(cell, 0, turned_at(cell, undirected));
            if (visits_.count(key)) continue;
            legal_[cell_key(cell)] = true;
            const std::int64_t cost = end_toll(cell, end_from_);
            Visit first;
            first.cost = cost;
            first.parent = key;
            first.cell = cell;
            first.start = true;
            first.written = serial;
            visits_[key] = first;
            open.push({cost + greed_ * estimate(cell) / greed_base, serial++, key});
        }
        const std::pair<std::size_t, std::size_t> layers = *span();
        const std::size_t low = layers.first, high = layers.second;
        std::optional<Path> best;
        std::int64_t best_cost = 0;
        const bool lazy = !oriented_ && spine_half_ == 0 && !tolled_ends_;
        std::vector<Pending> pending;
        const auto children = [&](const Pending& via, const auto& each) {
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer == via.here.cell.layer || !board_.routable(net_, layer)) continue;
                each(Cell{via.here.cell.column, via.here.cell.row, layer});
            }
        };
        const auto settle_pending = [&]() {
            if (!setup_.need_blockers || spine_half_ > 0) return;
            std::unordered_set<Key> settled_xy;
            const std::size_t cap = static_cast<std::size_t>(constants::pending_settle_cap.value);
            for (const Pending& via : pending) {
                if (via.done) continue;
                const Key xy = cell_key({via.here.cell.column, via.here.cell.row, 0});
                if (!settled_xy.insert(xy).second) continue;
                note_via(via.here.cell, [&](const auto& each) { children(via, [&](const Cell& cell) { if (!goal(cell)) each(cell); }); });
                if (settled_xy.size() >= cap) break;
            }
        };
        std::vector<Cell> dest_cells;
        while (!open.empty()) {
            const Open next = open.top();
            if (best && next.estimate >= best_cost) return best;
            open.pop();
            if (next.event != 0) {
                Pending& via = pending[next.event - 1];
                via.done = true;
                if (spine_half_ > 0) {
                    const Visit& here = via.here;
                    const std::int64_t run = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
                    const std::size_t way = static_cast<std::size_t>(here.heading);
                    const Cell hub{here.cell.column + run * step_x[way], here.cell.row + run * step_y[way], here.cell.layer};
                    const auto passable = [&](const Cell& cell) {
                        return open_cell(cell) && !barred(cell) && (!oriented_ || pair_clear(cell, here.heading, here.side)) && !(bound_ && parts(here.cell, cell));
                    };
                    bool clear = true;
                    for (std::int64_t step = 1; clear && step <= run; ++step)
                        clear = passable({here.cell.column + step * step_x[way], here.cell.row + step * step_y[way], here.cell.layer});
                    if (!clear) continue;
                    bool any_dest_open = false;
                    for (std::size_t layer = low; layer <= high; ++layer) {
                        if (layer == here.cell.layer || !board_.routable(net_, layer)) continue;
                        const Cell hub_on{hub.column, hub.row, layer};
                        if (open_cell(hub_on) && !barred(hub_on)) {
                            any_dest_open = true;
                            break;
                        }
                    }
                    if (!any_dest_open || !via_fits(hub)) continue;
                    const std::int64_t hop_penalty = (here.drilled && here.since_via < min_hop_cost_) ? via_ : 0;
                    const std::int64_t hub_dam = dam_toll(hub);
                    const std::int64_t leg_in = run * (here.heading % 2 == 0 ? straight : diagonal);
                    const Point hub_pt = point(hub);
                    const double apart = static_cast<double>(here.side) * static_cast<double>(pair_apart_) / 2;
                    std::uint32_t order = 0;
                    struct ViaTurn {
                        int delta = 0;
                        bool flip = false;
                    };
                    for (const ViaTurn vt : {ViaTurn{0, false}, ViaTurn{1, false}, ViaTurn{-1, false}, ViaTurn{2, false}, ViaTurn{-2, false}, ViaTurn{2, true}, ViaTurn{-2, true}}) {
                        const int delta = vt.delta;
                        if ((delta != 0 || vt.flip) && !oriented_) continue;
                        const int out = (here.heading + delta + directions) % directions;
                        const std::size_t leave = static_cast<std::size_t>(out);
                        const std::int64_t lc = hub.column + run * step_x[leave];
                        const std::int64_t lr = hub.row + run * step_y[leave];
                        const Cell land_check{lc, lr, here.cell.layer};
                        const Point land_pt = point(land_check);
                        if (land_pt.x < window_.x0 || land_pt.x > window_.x1 || land_pt.y < window_.y0 || land_pt.y > window_.y1) continue;
                        const int side = vt.flip ? -here.side : here.side;
                        const int via_h = (delta == 2 || delta == -2) ? (here.heading + (vt.flip ? -delta : delta) / 2 + directions) % directions : here.heading;
                        const Point first_via = beside(hub_pt, via_h, apart), second_via = beside(hub_pt, via_h, -apart);
                        if (here.drilled && (length_of(first_via, here.first_drill) < static_cast<double>(pair_apart_) || length_of(first_via, here.second_drill) < static_cast<double>(pair_apart_) ||
                                             length_of(second_via, here.first_drill) < static_cast<double>(pair_apart_) || length_of(second_via, here.second_drill) < static_cast<double>(pair_apart_)))
                            continue;
                        const int turn_steps = std::abs(delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
                        const std::int64_t leg_out = run * (out % 2 == 0 ? straight : diagonal);
                        const std::int64_t cost = here.cost + via_ + hop_penalty + leg_in + leg_out + turn_steps * turn_ + hub_dam;
                        const std::int64_t est = cost + greed_ * estimate(land_check) / greed_base;
                        if (best && est >= best_cost) continue;
                        if (bound_) {
                            const double off = static_cast<double>(here.side) * static_cast<double>(pair_offset_);
                            if (!bound_segment_clear(beside(hub_pt, here.heading, off), first_via, here.cell.layer) ||
                                !bound_segment_clear(beside(hub_pt, here.heading, -off), second_via, here.cell.layer))
                                continue;
                        }
                        if (!pair_drills(hub, via_h, here.side)) continue;
                        for (std::size_t layer = low; layer <= high; ++layer) {
                            if (layer == here.cell.layer || !board_.routable(net_, layer)) continue;
                            const std::int64_t ref_toll = ref_mismatch_toll(here.cell.layer, layer, hub_pt);
                            const std::int64_t layer_cost = cost + ref_toll;
                            const std::int64_t layer_est = est + ref_toll;
                            if (best && layer_est >= best_cost) continue;
                            if (bound_) {
                                const double out_off = static_cast<double>(side) * static_cast<double>(pair_offset_);
                                if (!bound_segment_clear(first_via, beside(hub_pt, out, out_off), layer) ||
                                    !bound_segment_clear(second_via, beside(hub_pt, out, -out_off), layer))
                                    continue;
                            }
                            bool passes = true;
                            Cell prev{hub.column, hub.row, layer};
                            for (std::int64_t step = 0; passes && step <= run; ++step) {
                                const Cell cell{hub.column + step * step_x[leave], hub.row + step * step_y[leave], layer};
                                passes = open_cell(cell) && !barred(cell) && (!oriented_ || pair_clear(cell, out, side)) && (step == 0 || !(bound_ && parts(prev, cell)));
                                prev = cell;
                            }
                            if (!passes) continue;
                            const Cell landing{lc, lr, layer};
                            const Key key = state_key(landing, side, turned_at(landing, out));
                            const auto known = visits_.find(key);
                            if (known != visits_.end() && (known->second.closed || known->second.cost < layer_cost || (known->second.cost == layer_cost && known->second.written <= via.serial))) continue;
                            visits_[key] = {layer_cost, via.key, landing, out, false, false, side, hub, true, delta == 0 ? here.straight_steps + 2 * run : run, true,
                                            first_via, second_via, via.serial, leg_out, vt.flip};
                            open.push({layer_est, via.serial, key, ++order, 0});
                        }
                    }
                    continue;
                }
                dest_cells.clear();
                children(via, [&](const Cell& cell) {
                    if ((!goal(cell) || !setup_.sense.empty()) && !open_cell(cell)) return;
                    dest_cells.push_back(cell);
                });
                if (dest_cells.empty()) continue;
                const bool primary_base = gang_side_clear(via.here.cell, false) && via_fits(via.here.cell, false);
                const bool can_alt = exact_gang() && !gang_alt_.empty();
                if (!primary_base && (!can_alt || !gang_side_clear(via.here.cell, true) || !via_fits(via.here.cell, true))) continue;
                std::uint32_t order = 0;
                for (const Cell& cell : dest_cells) {
                    bool use_alt = false;
                    if (!primary_base || !gang_side_clear(cell, false)) {
                        if (!can_alt || !gang_side_clear(via.here.cell, true) || !gang_side_clear(cell, true) || !via_fits(via.here.cell, true)) continue;
                        use_alt = true;
                    }
                    const std::int64_t cost = via.here.cost + via_ + ref_mismatch_toll(via.here.cell.layer, cell.layer, point(via.here.cell)) + crossing(via.here.cell, cell) + drilling(cell, use_alt) + hist_via(via.here.cell) + dam_toll(via.here.cell, use_alt);
                    const Key key = state_key(cell, via.here.side, turned_at(cell, undirected));
                    const auto found = visits_.find(key);
                    if (found != visits_.end() && (found->second.closed || found->second.cost < cost || (found->second.cost == cost && found->second.written < via.serial))) continue;
                    visits_[key] = {cost, via.key, cell, undirected, false, false, via.here.side, {}, false, undirected == via.here.heading ? via.here.straight_steps + 1 : 1, via.here.drilled,
                                    via.here.first_drill, via.here.second_drill, via.serial, 0};
                    open.push({cost + greed_ * estimate(cell) / greed_base, via.serial, key, ++order, 0});
                }
                continue;
            }
            Visit& visit = visits_[next.key];
            if (visit.closed) continue;
            visit.closed = true;
            if (++opened_ > setup_.budget) {
                exhausted_ = !best;
                settle_pending();
                return best;
            }
            const Visit here = visit;
            const int via_in_heading = (!here.start && here.heading == undirected) ? visits_.at(here.parent).heading : undirected;
            const auto arriving_ok = [&]() {
                if (!oriented_) return true;
                if (gated_ends_.count(cell_key(here.cell)) == 0 && end_heading_ != undirected) {
                    int diff = std::abs(here.heading - end_heading_);
                    diff = std::min(diff, directions - diff);
                    if (diff > sharpest) return false;
                }
                if (!tolled_ends_ || gated_ends_.count(cell_key(here.cell)) != 0) return true;
                const Point gp = point(here.cell);
                if (length_of(gp, end_to_) < static_cast<double>(setup_.pitch)) return true;
                const std::size_t h = static_cast<std::size_t>(here.heading);
                return static_cast<Nm>(step_x[h]) * (end_to_.x - gp.x) + static_cast<Nm>(step_y[h]) * (end_to_.y - gp.y) >= 0;
            };
            if (goal(here.cell) && (!oriented_ || (here.heading != undirected && here.side != 0 && here.straight_steps >= least_run_ &&
                                                          facing(here.heading, far_axis_) == here.side &&
                                                          (gated_ends_.count(cell_key(here.cell)) == 0 ? arriving_ok() : here.heading == end_heading_)))) {
                if (!tolled_ends_) {
                    if (setup_.soft_from != 0) {
                        std::unordered_set<Key> landed;
                        for (Key key = next.key;; key = visits_.at(key).parent) {
                            const Visit& step = visits_.at(key);
                            if (step.heading == undirected) landed.insert(cell_key({step.cell.column, step.cell.row, 0}));
                            if (step.start) break;
                        }
                        for (const Pending& via : pending)
                            if (!via.done && landed.count(cell_key({via.here.cell.column, via.here.cell.row, 0})) != 0) via_fits(via.here.cell);
                    }
                    return trace(next.key);
                }
                const std::int64_t cost = here.cost + end_toll(here.cell, end_to_);
                if (!best || cost < best_cost) {
                    crossed_.clear();
                    best = trace(next.key);
                    best_cost = cost;
                }
            }
            const auto relax = [&](const Cell& cell, int heading, std::int64_t cost, std::int64_t since_via) {
                int side = here.side;
                if (oriented_ && side == 0) {
                    side = heading == undirected ? 0 : facing(heading, near_axis_);
                    if (side == 0) return;
                }
                const Key key = state_key(cell, side, turned_at(cell, heading));
                const auto found = visits_.find(key);
                if (found != visits_.end() && (found->second.closed || found->second.cost <= cost)) return;
                visits_[key] = {cost, next.key, cell, heading, false, false, side, {}, false, heading == here.heading ? here.straight_steps + 1 : 1, here.drilled, here.first_drill, here.second_drill, serial, since_via};
                open.push({cost + greed_ * estimate(cell) / greed_base, serial++, key});
            };
            for (int heading = 0; heading < directions; ++heading) {
                int bend = 0;
                std::int64_t via_rev_cost = 0;
                if (here.heading != undirected) {
                    bend = std::abs(heading - here.heading);
                    bend = std::min(bend, directions - bend);
                    if (bend > sharpest) continue;
                    if (bend > 0 && here.straight_steps < least_run_) continue;
                } else if (via_in_heading != undirected) {
                    int via_bend = std::abs(heading - via_in_heading);
                    via_bend = std::min(via_bend, directions - via_bend);
                    if (via_bend == directions / 2) via_rev_cost = single_via_rev_;
                    else if (via_bend > sharpest) bend = via_bend;
                }
                if (here.start) {
                    if (here.heading == undirected && stub_blocks_heading(here.cell, heading)) continue;
                    if (gated_starts_.count(cell_key(here.cell)) != 0) {
                        if (heading != start_heading_) continue;
                    } else {
                        if (oriented_ && start_heading_ != undirected) {
                            int diff = std::abs(heading - start_heading_);
                            diff = std::min(diff, directions - diff);
                            if (diff > sharpest) continue;
                        }
                        if (oriented_ && tolled_ends_) {
                            const Point sp = point(here.cell);
                            if (length_of(sp, end_from_) >= static_cast<double>(setup_.pitch)) {
                                const std::size_t h = static_cast<std::size_t>(heading);
                                if (static_cast<Nm>(step_x[h]) * (sp.x - end_from_.x) + static_cast<Nm>(step_y[h]) * (sp.y - end_from_.y) < 0) continue;
                            }
                        }
                    }
                }
                const Cell cell{here.cell.column + step_x[heading], here.cell.row + step_y[heading], here.cell.layer};
                if ((oriented_ || !goal(cell)) && barred(cell)) continue;
                if ((!goal(cell) || !setup_.sense.empty()) && !open_cell(cell)) continue;
                const bool split_step = (bound_ || (soft_split_active_ && layer_has_split_[here.cell.layer] != 0)) && parts(here.cell, cell);
                if (bound_ && split_step) continue;
                if (oriented_) {
                    const int side = here.side != 0 ? here.side : facing(heading, near_axis_);
                    if (side == 0 || !pair_clear(cell, heading, side)) continue;
                    if (here.drilled && !clear_of_drills(cell, heading, side, here)) continue;
                    if (here.heading == undirected && !pair_clear(here.cell, heading, side)) continue;
                    if (bend > 0 && !corner_clear(here.cell, here.heading, heading, side)) continue;
                }
                const std::int64_t step_len = heading % 2 == 0 ? straight : diagonal;
                relax(cell, heading, here.cost + step_len + bend * turn_ + via_rev_cost + crossing(here.cell, cell) + stray(cell, step_len) + hist_step(cell, step_len) + xtalk_step(cell, heading, step_len) + (split_step ? soft_split_cost_ : std::int64_t{0}),
                      here.drilled ? here.since_via + step_len : 0);
            }
            if (spine_half_ > 0) {
                if (spine_via_ == 0 || here.start || here.heading == undirected || here.cell.layer < low || here.cell.layer > high) continue;
                const std::int64_t run = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
                const std::size_t way = static_cast<std::size_t>(here.heading);
                const std::int64_t hc = here.cell.column + run * step_x[way];
                const std::int64_t hr = here.cell.row + run * step_y[way];
                const Point hub_pt = point({hc, hr, here.cell.layer});
                if (hub_pt.x < window_.x0 || hub_pt.x > window_.x1 || hub_pt.y < window_.y0 || hub_pt.y > window_.y1) continue;
                bool has_other_layer = false;
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer != here.cell.layer && board_.routable(net_, layer)) {
                        has_other_layer = true;
                        break;
                    }
                }
                if (!has_other_layer) continue;
                const std::int64_t hop_penalty = (here.drilled && here.since_via < min_hop_cost_) ? via_ : 0;
                const std::int64_t leg_in = run * (here.heading % 2 == 0 ? straight : diagonal);
                bool any_delta = false;
                std::int64_t min_f = 0;
                for (const int delta : {0, 1, -1, 2, -2}) {
                    if (delta != 0 && !oriented_) continue;
                    const int out = (here.heading + delta + directions) % directions;
                    const std::size_t leave = static_cast<std::size_t>(out);
                    const std::int64_t lc = hc + run * step_x[leave];
                    const std::int64_t lr = hr + run * step_y[leave];
                    const Cell landing{lc, lr, here.cell.layer};
                    const Point land_pt = point(landing);
                    if (land_pt.x < window_.x0 || land_pt.x > window_.x1 || land_pt.y < window_.y0 || land_pt.y > window_.y1) continue;
                    const int turn_steps = std::abs(delta);
                    const std::int64_t leg_out = run * (out % 2 == 0 ? straight : diagonal);
                    const std::int64_t f_lb = here.cost + via_ + hop_penalty + leg_in + leg_out + turn_steps * turn_ + greed_ * estimate(landing) / greed_base;
                    if (!any_delta || f_lb < min_f) {
                        min_f = f_lb;
                        any_delta = true;
                    }
                }
                if (!any_delta || (best && min_f >= best_cost)) continue;
                pending.push_back({here, next.key, serial, false});
                open.push({min_f, serial++, 0, 0, pending.size()});
                continue;
            }
            if (flat_ || setup_.surface || here.start || here.cell.layer < low || here.cell.layer > high) continue;
            if (lazy && drill_.count(cell_key({here.cell.column, here.cell.row, 0})) == 0) {
                if (can_defer_via(here.cell)) {
                    pending.push_back({here, next.key, serial, false});
                    open.push({here.cost + via_ + greed_ * estimate(here.cell) / greed_base, serial++, 0, 0, pending.size()});
                    continue;
                }
            }
            dest_cells.clear();
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer == here.cell.layer || !board_.routable(net_, layer)) continue;
                const Cell cell{here.cell.column, here.cell.row, layer};
                if ((!goal(cell) || !setup_.sense.empty()) && !open_cell(cell)) continue;
                dest_cells.push_back(cell);
            }
            if (dest_cells.empty()) continue;
            const bool primary_base = gang_side_clear(here.cell, false) && via_fits(here.cell, false);
            const bool can_alt = exact_gang() && !gang_alt_.empty();
            if (!primary_base && (!can_alt || !gang_side_clear(here.cell, true) || !via_fits(here.cell, true))) continue;
            for (const Cell& cell : dest_cells) {
                bool use_alt = false;
                if (!primary_base || !gang_side_clear(cell, false)) {
                    if (!can_alt || !gang_side_clear(here.cell, true) || !gang_side_clear(cell, true) || !via_fits(here.cell, true)) continue;
                    use_alt = true;
                }
                relax(cell, undirected, here.cost + via_ + ref_mismatch_toll(here.cell.layer, cell.layer, point(here.cell)) + crossing(here.cell, cell) + drilling(cell, use_alt) + hist_via(here.cell) + dam_toll(here.cell, use_alt), 0);
            }
        }
        settle_pending();
        return best;
    }

    template <typename Children> void note_via(const Cell& cell, const Children& children) {
        const Key site = cell_key({cell.column, cell.row, 0});
        const auto known = drill_.find(site);
        if (known != drill_.end()) {
            const auto alt_known = drill_.find(cell_key({cell.column, cell.row, 1}));
            if ((known->second & val_free) != 0 || (alt_known != drill_.end() && (alt_known->second & val_free) != 0))
                children([&](const Cell& child) { open_cell(child); });
            return;
        }
        std::vector<std::size_t> found;
        bool clashes = false;
        const std::vector<Item>* vias = nullptr;
        Item probe;
        bool alt = false;
        if (!note_via_probe(cell, found, clashes, vias, probe, alt)) return;
        std::vector<std::size_t> named = found;
        if (!clashes)
            children([&](const Cell& child) {
                if (legal_.count(cell_key(child)) != 0) return;
                for (const std::size_t id : track_conflicts(child)) named.push_back(id);
            });
        if (std::all_of(named.begin(), named.end(), [&](std::size_t id) { return blockers_.count(id) != 0; })) return;
        if (exact_gang() ? !gang_pierces_safely_cached(point(cell), *vias, alt) : !pierces_safely_cached(probe)) return;
        for (const std::size_t id : found) blockers_.insert(id);
        if (!clashes) children([&](const Cell& child) { open_cell(child); });
    }

    std::vector<std::size_t> track_conflicts(const Cell& cell) const {
        const Point at = point(cell);
        if (at.x < window_.x0 || at.x > window_.x1 || at.y < window_.y0 || at.y > window_.y1) return {};
        Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
        if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) return {};
        std::vector<std::size_t> found = world_.conflicts(probe);
        if (partner_ != no_net) found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_; }), found.end());
        return found;
    }

    Path trace(Key end) {
        Path path;
        std::vector<const Visit*> chain;
        for (Key key = end;; key = visits_.at(key).parent) {
            chain.push_back(&visits_.at(key));
            if (visits_.at(key).start) break;
        }
        for (const Visit* visit : chain) {
            const auto track_soft = soft_.find(cell_key(visit->cell));
            if (track_soft != soft_.end())
                for (const std::size_t id : track_soft->second)
                    if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
            if (!visit->start && visit->heading == undirected) {
                const bool alt = use_alt_gang(visits_.at(visit->parent).cell, visit->cell);
                const auto via_soft = soft_drill_.find(cell_key({visit->cell.column, visit->cell.row, alt ? std::size_t{1} : std::size_t{0}}));
                if (via_soft != soft_drill_.end())
                    for (const std::size_t id : via_soft->second)
                        if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
            }
        }
        std::reverse(chain.begin(), chain.end());
        std::size_t from = 0;
        const auto flush = [&](std::size_t to) {
            if (to == from) return;
            const Point a = point(chain[from]->cell), b = point(chain[to]->cell);
            Nm half = halves_[chain[from]->cell.layer];
            for (std::size_t step = from; step <= to; ++step) half = std::min(half, half_at(chain[step]->cell));
            path.items.push_back(own({ItemKind::track, net_, chain[from]->cell.layer, chain[from]->cell.layer, capsule(a, b, half), 0, {}, 0}));
            path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
            path.length += length_of(a, b);
            from = to;
        };
        for (std::size_t index = 1; index < chain.size(); ++index) {
            if (chain[index]->cell.layer != chain[index - 1]->cell.layer) {
                flush(index - 1);
                if (chain[index]->jumped) {
                    const Point before = point(chain[index - 1]->cell), hub = point(chain[index]->hub), after = point(chain[index]->cell);
                    path.items.push_back(own({ItemKind::track, net_, chain[index - 1]->cell.layer, chain[index - 1]->cell.layer, capsule(before, hub, half_at(chain[index - 1]->cell)), 0, {}, 0}));
                    Item v = own(via(board_, net_, hub));
                    if (chain[index]->flipped) v.guard = 1;
                    path.items.push_back(v);
                    path.items.push_back(own({ItemKind::track, net_, chain[index]->cell.layer, chain[index]->cell.layer, capsule(hub, after, half_at(chain[index]->cell)), 0, {}, 0}));
                    path.length += length_of(before, hub) + length_of(hub, after);
                } else if (gang_.empty()) {
                    path.items.push_back(own(via(board_, net_, point(chain[index]->cell))));
                } else {
                    const std::optional<Point> prev_pt = (index >= 2 && chain[index - 2]->cell.layer == chain[index - 1]->cell.layer)
                                                             ? std::optional<Point>{point(chain[index - 2]->cell)}
                                                             : std::nullopt;
                    const std::optional<Point> next_pt = (index + 1 < chain.size() && chain[index + 1]->cell.layer == chain[index]->cell.layer)
                                                             ? std::optional<Point>{point(chain[index + 1]->cell)}
                                                             : std::nullopt;
                    emit_gang(path, chain[index - 1]->cell, chain[index]->cell, prev_pt, next_pt);
                }
                ++path.vias;
                from = index;
                continue;
            }
            if (index + 1 < chain.size() && chain[index + 1]->cell.layer == chain[index]->cell.layer && chain[index + 1]->heading == chain[index]->heading &&
                half_at(chain[index + 1]->cell) == half_at(chain[index]->cell) && half_at(chain[index]->cell) == half_at(chain[index - 1]->cell))
                continue;
            flush(index);
        }
        return path;
    }

    bool can_run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, std::int64_t& min_col, std::int64_t& max_col, std::int64_t& min_row, std::int64_t& max_row,
                      std::vector<std::int32_t>& layer_to_slot, std::vector<std::size_t>& slot_to_layer) const {
        if (oriented_ || spine_half_ > 0 || tolled_ends_) return false;
        const std::size_t layer_count = board_.rules.layers.size();
        layer_to_slot.assign(layer_count, -1);
        slot_to_layer.clear();
        if (flat_) {
            std::vector<char> goal_layers(layer_count, 0);
            bool any_shared = false;
            for (const Cell& cell : goal_cells)
                if (cell.layer < layer_count) goal_layers[cell.layer] = 1;
            for (const Cell& cell : starts) {
                if (cell.layer < layer_count && board_.routable(net_, cell.layer) && goal_layers[cell.layer] != 0) {
                    any_shared = true;
                    break;
                }
            }
            for (const Cell& cell : starts) {
                if (cell.layer >= layer_count || !board_.routable(net_, cell.layer)) continue;
                if (any_shared && goal_layers[cell.layer] == 0) continue;
                if (layer_to_slot[cell.layer] >= 0) continue;
                layer_to_slot[cell.layer] = static_cast<std::int32_t>(slot_to_layer.size());
                slot_to_layer.push_back(cell.layer);
            }
        } else if (setup_.surface) {
            for (std::size_t layer = 0; layer < layer_count; ++layer) {
                if (layer != 0 && layer + 1 != layer_count) continue;
                if (!board_.routable(net_, layer)) continue;
                layer_to_slot[layer] = static_cast<std::int32_t>(slot_to_layer.size());
                slot_to_layer.push_back(layer);
            }
        } else {
            for (std::size_t layer = 0; layer < layer_count; ++layer) {
                if (!board_.routable(net_, layer)) continue;
                layer_to_slot[layer] = static_cast<std::int32_t>(slot_to_layer.size());
                slot_to_layer.push_back(layer);
            }
        }
        if (slot_to_layer.empty()) return false;
        min_col = floor_div(window_.x0 - board_.outline.x0, setup_.pitch) - 1;
        max_col = floor_div(window_.x1 - board_.outline.x0, setup_.pitch) + 1;
        min_row = floor_div(window_.y0 - board_.outline.y0, setup_.pitch) - 1;
        max_row = floor_div(window_.y1 - board_.outline.y0, setup_.pitch) + 1;
        for (const Cell& cell : starts) {
            min_col = std::min(min_col, cell.column);
            max_col = std::max(max_col, cell.column);
            min_row = std::min(min_row, cell.row);
            max_row = std::max(max_row, cell.row);
        }
        for (const Cell& cell : goal_cells) {
            min_col = std::min(min_col, cell.column);
            max_col = std::max(max_col, cell.column);
            min_row = std::min(min_row, cell.row);
            max_row = std::max(max_row, cell.row);
        }
        if (max_col < min_col || max_row < min_row) return false;
        const std::uint64_t cols = static_cast<std::uint64_t>(max_col - min_col + 1);
        const std::uint64_t rows = static_cast<std::uint64_t>(max_row - min_row + 1);
        const std::uint64_t slots = cols * rows * static_cast<std::uint64_t>(slot_to_layer.size());
        return slots <= static_cast<std::uint64_t>(constants::flat_limit.value);
    }

    std::optional<Path> run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, const std::vector<Box>& targets, const std::vector<double>& field, bool strict_corridor,
                                 std::size_t budget_limit) {
        std::int64_t min_col = 0, max_col = 0, min_row = 0, max_row = 0;
        std::vector<std::int32_t> layer_to_slot;
        std::vector<std::size_t> slot_to_layer;
        if (!can_run_flat(starts, goal_cells, min_col, max_col, min_row, max_row, layer_to_slot, slot_to_layer)) return std::nullopt;
        const std::size_t cols = static_cast<std::size_t>(max_col - min_col + 1);
        const std::size_t rows = static_cast<std::size_t>(max_row - min_row + 1);
        const std::size_t xy_size = cols * rows;
        const std::size_t total_slots = slot_to_layer.size() * xy_size;
        FlatArena& arena = flat_arena;
        const std::uint32_t visit_s = bump_visits(arena.visit_stamp, arena.visits, total_slots);
        const std::uint32_t legal_s = bump_gen(arena.legal_stamp, arena.legal_gen, total_slots);
        const std::uint32_t drill_s = bump_gen(arena.drill_stamp, arena.drill_gen, xy_size);
        const std::uint32_t goal_s = bump_gen(arena.goal_stamp, arena.goal_gen, total_slots);
        const std::uint32_t est_s = bump_gen(arena.est_stamp, arena.est_gen, xy_size);
        const std::uint32_t under_s = (bound_ || soft_split_active_) ? bump_gen(arena.under_stamp, arena.under_gen, total_slots) : 0;
        const std::uint32_t xtalk_s = xtalk_active_ ? bump_gen(arena.xtalk_stamp, arena.xtalk_gen, total_slots) : 0;
        if (arena.legal_val.size() < total_slots) arena.legal_val.resize(total_slots, 0);
        if (arena.drill_val.size() < xy_size) arena.drill_val.resize(xy_size, 0);
        if (arena.est_val.size() < xy_size) arena.est_val.resize(xy_size, 0);
        if ((bound_ || soft_split_active_) && arena.under_val.size() < total_slots) arena.under_val.resize(total_slots, 0);
        if (xtalk_active_ && arena.xtalk_val.size() < total_slots) arena.xtalk_val.resize(total_slots, {});
        std::unordered_map<std::uint32_t, std::vector<std::size_t>> soft_flat, soft_drill_flat, soft_drill_alt_flat;
        const auto in_bounds = [&](std::int64_t column, std::int64_t row) { return column >= min_col && column <= max_col && row >= min_row && row <= max_row; };
        const auto xy_of = [&](std::int64_t column, std::int64_t row) -> std::uint32_t {
            return static_cast<std::uint32_t>(static_cast<std::size_t>(row - min_row) * cols + static_cast<std::size_t>(column - min_col));
        };
        const auto slot_of = [&](std::size_t layer, std::uint32_t xy) -> std::uint32_t {
            return static_cast<std::uint32_t>(static_cast<std::size_t>(layer_to_slot[layer]) * xy_size + static_cast<std::size_t>(xy));
        };
        const auto decode = [&](std::uint32_t slot) -> Cell {
            const std::size_t ls = static_cast<std::size_t>(slot) / xy_size;
            const std::size_t xy = static_cast<std::size_t>(slot) % xy_size;
            return Cell{min_col + static_cast<std::int64_t>(xy % cols), min_row + static_cast<std::int64_t>(xy / cols), slot_to_layer[ls]};
        };
        const bool has_way = setup_.guide != nullptr && way_ != nullptr && !way_->empty();
        std::size_t guide_cells = 0;
        if (has_way) {
            const GlobalGuide& g = *setup_.guide;
            std::size_t g_slots = 0;
            for (const std::int32_t s : g.slot_of)
                if (s >= 0) g_slots = std::max(g_slots, static_cast<std::size_t>(s) + 1);
            guide_cells = g_slots * g.rows * g.columns;
            arena.way_mask.assign(guide_cells, 0);
            for (const std::uint32_t node : *way_)
                if (node < guide_cells) arena.way_mask[node] = 1;
            if (strict_corridor) {
                arena.corridor_mask.assign(guide_cells, 0);
                const std::size_t plane_sz = g.rows * g.columns;
                const auto dilate = [&](std::uint32_t node) {
                    if (node >= guide_cells) return;
                    const std::size_t gs = node / plane_sz, rem = node % plane_sz, gr = rem / g.columns, gc = rem % g.columns;
                    for (int dr = -1; dr <= 1; ++dr) {
                        const std::int64_t nr = static_cast<std::int64_t>(gr) + dr;
                        if (nr < 0 || nr >= static_cast<std::int64_t>(g.rows)) continue;
                        for (int dc = -1; dc <= 1; ++dc) {
                            const std::int64_t nc = static_cast<std::int64_t>(gc) + dc;
                            if (nc < 0 || nc >= static_cast<std::int64_t>(g.columns)) continue;
                            arena.corridor_mask[(gs * g.rows + static_cast<std::size_t>(nr)) * g.columns + static_cast<std::size_t>(nc)] = 1;
                        }
                    }
                };
                for (const std::uint32_t node : *way_) dilate(node);
                for (const Cell& cell : starts)
                    if (const auto node = g.node_of(point(cell), cell.layer)) dilate(*node);
                for (const Cell& cell : goal_cells)
                    if (const auto node = g.node_of(point(cell), cell.layer)) dilate(*node);
            }
        }
        const auto in_corridor = [&](const Cell& cell) -> bool {
            if (!strict_corridor || !has_way) return true;
            const auto node = setup_.guide->node_of(point(cell), cell.layer);
            return !node || (*node < guide_cells && arena.corridor_mask[*node] != 0);
        };
        const auto stray_flat = [&](const Cell& cell, std::int64_t length) -> std::int64_t {
            if (!has_way) return 0;
            const auto node = setup_.guide->node_of(point(cell), cell.layer);
            if (!node || (*node < guide_cells && arena.way_mask[*node] != 0)) return 0;
            return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
        };
        const auto xtalk_flat = [&](std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) -> std::int64_t {
            if (!xtalk_active_) return 0;
            if (arena.xtalk_gen[slot] != xtalk_s) {
                arena.xtalk_gen[slot] = xtalk_s;
                arena.xtalk_val[slot] = world_.xtalk_axes(cell.layer, point(cell), net_, partner_, xtalk_coplanar_, xtalk_broadside_);
            }
            return xtalk_cost(arena.xtalk_val[slot], heading, length);
        };
        const auto under_flat = [&](std::uint32_t slot, const Cell& cell) -> int {
            if (arena.under_gen[slot] == under_s) return arena.under_val[slot];
            const int ground = world_.ground_under(cell.layer, point(cell));
            arena.under_gen[slot] = under_s;
            arena.under_val[slot] = ground;
            return ground;
        };
        const auto parts_flat = [&](std::uint32_t from_slot, const Cell& from, std::uint32_t to_slot, const Cell& to) -> bool {
            const int before = under_flat(from_slot, from), after = under_flat(to_slot, to);
            if (before > 0 && after == 0) return !world_.gap_holds(to.layer, point(to), net_);
            if (before > 0 ? after != before : before < 0 && after < 0) return true;
            if (before > 0) {
                const Point p0 = point(from), p1 = point(to);
                const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
                const int middle = world_.ground_under(to.layer, mid);
                if (middle == 0 ? !world_.gap_holds(to.layer, mid, net_) : middle != before) return true;
            }
            return false;
        };
        const auto open_flat = [&](std::uint32_t slot, const Cell& cell) -> bool {
            if (arena.legal_gen[slot] == legal_s) return (arena.legal_val[slot] & val_free) != 0;
            const Point at = point(cell);
            std::uint8_t val = 0;
            if (at.x >= window_.x0 && at.x <= window_.x1 && at.y >= window_.y0 && at.y <= window_.y1) {
                const Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
                if (within(probe.shape, board_.outline, board_.rules.edge_clearance)) {
                    if (setup_.soft_from == 0) {
                        std::size_t blocker = 0;
                        if (!world_.first_conflict_ignoring(probe, partner_, &blocker)) {
                            if (!shunned(probe)) val = val_free;
                        } else {
                            blockers_.insert(blocker);
                        }
                    } else {
                        world_.conflicts_into(probe, arena.scratch, partner_);
                        if (arena.scratch.empty()) {
                            if (!shunned(probe)) val = val_free;
                        } else {
                            for (const std::size_t id : arena.scratch) blockers_.insert(id);
                            if (soft(arena.scratch) && !shunned(probe)) {
                                val = static_cast<std::uint8_t>(val_free | val_soft);
                                soft_flat[slot] = arena.scratch;
                            }
                        }
                    }
                }
            }
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = val;
            return (val & val_free) != 0;
        };
        std::vector<Cell> open_goals;
        for (const Cell& cell : goal_cells) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            const std::uint32_t s = slot_of(cell.layer, xy_of(cell.column, cell.row));
            if (open_flat(s, cell)) open_goals.push_back(cell);
        }
        for (const Cell& cell : (!open_goals.empty() || !setup_.sense.empty()) ? open_goals : goal_cells) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            arena.goal_gen[slot_of(cell.layer, xy_of(cell.column, cell.row))] = goal_s;
        }
        const auto crossing_flat = [&](std::uint32_t from_slot, std::uint32_t to_slot) -> std::int64_t {
            if (arena.legal_gen[to_slot] != legal_s || (arena.legal_val[to_slot] & val_soft) == 0) return 0;
            const auto found = soft_flat.find(to_slot);
            if (found == soft_flat.end()) return 0;
            if (arena.legal_gen[from_slot] != legal_s || (arena.legal_val[from_slot] & val_soft) == 0) return ride_ + toll(found->second, nullptr);
            const auto before = soft_flat.find(from_slot);
            return ride_ + toll(found->second, before == soft_flat.end() ? nullptr : &before->second);
        };
        const auto drilling_flat = [&](std::uint32_t xy, bool alt) -> std::int64_t {
            if (arena.drill_gen[xy] != drill_s) return 0;
            if (!alt) {
                if ((arena.drill_val[xy] & val_soft) == 0) return 0;
                const auto found = soft_drill_flat.find(xy);
                return found == soft_drill_flat.end() ? 0 : toll(found->second, nullptr);
            }
            if ((arena.drill_val[xy] & val_alt_soft) == 0) return 0;
            const auto found = soft_drill_alt_flat.find(xy);
            return found == soft_drill_alt_flat.end() ? 0 : toll(found->second, nullptr);
        };
        const auto dam_toll_flat = [&](std::uint32_t xy, bool alt) -> std::int64_t {
            if (arena.drill_gen[xy] != drill_s) return 0;
            return (arena.drill_val[xy] & (alt ? val_alt_tight_dam : val_tight_dam)) != 0 ? pad_dam_toll_ : 0;
        };
        const auto via_fits_flat = [&](std::uint32_t xy, const Cell& cell, bool alt) -> bool {
            if (alt && (!exact_gang() || gang_alt_.empty())) return false;
            if (arena.drill_gen[xy] != drill_s) {
                std::vector<std::size_t> found;
                const std::uint8_t val = evaluate_via_cell(cell, found);
                if ((val & val_soft) != 0) soft_drill_flat[xy] = std::move(found);
                arena.drill_gen[xy] = drill_s;
                arena.drill_val[xy] = val;
            }
            if (!alt) return (arena.drill_val[xy] & val_free) != 0;
            if ((arena.drill_val[xy] & val_alt_tested) == 0) {
                std::vector<std::size_t> found;
                const std::uint8_t alt_val = evaluate_gang_orient(point(cell), true, found);
                if ((alt_val & val_soft) != 0) soft_drill_alt_flat[xy] = std::move(found);
                arena.drill_val[xy] = static_cast<std::uint8_t>(arena.drill_val[xy] | val_alt_tested |
                                                                ((alt_val & val_free) != 0 ? val_alt_free : 0) |
                                                                ((alt_val & val_soft) != 0 ? val_alt_soft : 0) |
                                                                ((alt_val & val_tight_dam) != 0 ? val_alt_tight_dam : 0));
            }
            return (arena.drill_val[xy] & val_alt_free) != 0;
        };
        const auto estimate_flat = [&](std::uint32_t xy, const Cell& cell) -> std::int64_t {
            const Point at = point(cell);
            if (arena.est_gen[xy] != est_s) {
                std::int64_t best_d = -1;
                for (const Box& target : targets) {
                    const std::int64_t dx = std::max<Nm>({target.x0 - at.x, at.x - target.x1, 0}) / setup_.pitch;
                    const std::int64_t dy = std::max<Nm>({target.y0 - at.y, at.y - target.y1, 0}) / setup_.pitch;
                    const std::int64_t value = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
                    if (best_d < 0 || value < best_d) best_d = value;
                }
                arena.est_gen[xy] = est_s;
                arena.est_val[xy] = best_d;
            }
            std::int64_t best = arena.est_val[xy];
            if (!field.empty())
                if (const std::optional<std::uint32_t> node = setup_.guide->node_of(at, cell.layer)) {
                    const double coarse = field[*node] - 2;
                    if (coarse > 0 && std::isfinite(coarse)) best = std::max(best, static_cast<std::int64_t>(coarse * static_cast<double>(setup_.guide->cell) / static_cast<double>(setup_.pitch)) * straight);
                }
            return best;
        };
        const auto trace_flat = [&](std::uint32_t end_slot) -> Path {
            Path path;
            std::vector<std::uint32_t> chain_slots;
            for (std::uint32_t s = end_slot;; s = arena.visits[s].parent) {
                chain_slots.push_back(s);
                if ((arena.visits[s].flags & flag_start) != 0) break;
            }
            for (const std::uint32_t s : chain_slots) {
                if (arena.legal_gen[s] == legal_s && (arena.legal_val[s] & val_soft) != 0) {
                    const auto found = soft_flat.find(s);
                    if (found != soft_flat.end())
                        for (const std::size_t id : found->second)
                            if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
                }
                if ((arena.visits[s].flags & flag_start) == 0 && arena.visits[s].heading == static_cast<std::uint8_t>(undirected)) {
                    const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(s) % xy_size);
                    const bool alt = use_alt_gang(decode(arena.visits[s].parent), decode(s));
                    if (arena.drill_gen[xy] == drill_s && (arena.drill_val[xy] & (alt ? val_alt_soft : val_soft)) != 0) {
                        const auto& drill_map = alt ? soft_drill_alt_flat : soft_drill_flat;
                        const auto found = drill_map.find(xy);
                        if (found != drill_map.end())
                            for (const std::size_t id : found->second)
                                if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
                    }
                }
            }
            std::reverse(chain_slots.begin(), chain_slots.end());
            std::vector<Cell> cells;
            cells.reserve(chain_slots.size());
            for (const std::uint32_t s : chain_slots) cells.push_back(decode(s));
            std::size_t from = 0;
            const auto flush = [&](std::size_t to) {
                if (to == from) return;
                const Point a = point(cells[from]), b = point(cells[to]);
                Nm half = halves_[cells[from].layer];
                for (std::size_t step = from; step <= to; ++step) half = std::min(half, half_at(cells[step]));
                path.items.push_back(own({ItemKind::track, net_, cells[from].layer, cells[from].layer, capsule(a, b, half), 0, {}, 0}));
                path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
                path.length += length_of(a, b);
                from = to;
            };
            for (std::size_t index = 1; index < cells.size(); ++index) {
                if (cells[index].layer != cells[index - 1].layer) {
                    flush(index - 1);
                    if (gang_.empty()) {
                        path.items.push_back(own(via(board_, net_, point(cells[index]))));
                    } else {
                        const std::optional<Point> prev_pt = (index >= 2 && cells[index - 2].layer == cells[index - 1].layer)
                                                                 ? std::optional<Point>{point(cells[index - 2])}
                                                                 : std::nullopt;
                        const std::optional<Point> next_pt = (index + 1 < cells.size() && cells[index + 1].layer == cells[index].layer)
                                                                 ? std::optional<Point>{point(cells[index + 1])}
                                                                 : std::nullopt;
                        emit_gang(path, cells[index - 1], cells[index], prev_pt, next_pt);
                    }
                    ++path.vias;
                    from = index;
                    continue;
                }
                if (index + 1 < cells.size() && cells[index + 1].layer == cells[index].layer &&
                    arena.visits[chain_slots[index + 1]].heading == arena.visits[chain_slots[index]].heading &&
                    half_at(cells[index + 1]) == half_at(cells[index]) && half_at(cells[index]) == half_at(cells[index - 1]))
                    continue;
                flush(index);
            }
            return path;
        };
        arena.heap.clear();
        arena.pending.clear();
        const auto heap_push = [&](const FlatOpen& item) { heap4_push(arena.heap, item); };
        const auto heap_pop = [&]() -> FlatOpen { return heap4_pop(arena.heap); };
        std::uint64_t serial = 0;
        std::vector<Cell> sound;
        for (const Cell& cell : starts) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            const std::uint32_t s = slot_of(cell.layer, xy_of(cell.column, cell.row));
            if (open_flat(s, cell)) sound.push_back(cell);
        }
        for (const Cell& cell : sound.empty() ? starts : sound) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            const std::uint32_t xy = xy_of(cell.column, cell.row);
            const std::uint32_t s = slot_of(cell.layer, xy);
            if (arena.visits[s].stamp == visit_s) continue;
            if (arena.legal_gen[s] != legal_s) {
                arena.legal_gen[s] = legal_s;
                arena.legal_val[s] = val_free;
            } else {
                arena.legal_val[s] = static_cast<std::uint8_t>(arena.legal_val[s] | val_free);
            }
            arena.visits[s] = {0, s, visit_s, serial, static_cast<std::uint8_t>(undirected), flag_start};
            heap_push({greed_ * estimate_flat(xy, cell) / greed_base, serial++, s, 0, 0});
        }
        const std::pair<std::size_t, std::size_t> layers = *span();
        const std::size_t low = layers.first, high = layers.second;
        const bool has_lanes = !lanes_.empty();
        const auto note_via_flat = [&](std::uint32_t xy, const Cell& cell, std::size_t from_layer) {
            if (arena.drill_gen[xy] == drill_s) {
                const bool any_free = (arena.drill_val[xy] & val_free) != 0 || ((arena.drill_val[xy] & val_alt_free) != 0);
                if (any_free)
                    for (std::size_t layer = low; layer <= high; ++layer) {
                        if (layer == from_layer || layer_to_slot[layer] < 0) continue;
                        const std::uint32_t cs = slot_of(layer, xy);
                        if (arena.goal_gen[cs] != goal_s) open_flat(cs, {cell.column, cell.row, layer});
                    }
                return;
            }
            std::vector<std::size_t> found;
            bool clashes = false;
            const std::vector<Item>* vias = nullptr;
            Item probe;
            bool alt = false;
            if (!note_via_probe(cell, found, clashes, vias, probe, alt)) return;
            arena.scratch2 = found;
            if (!clashes)
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer == from_layer || layer_to_slot[layer] < 0) continue;
                    const std::uint32_t cs = slot_of(layer, xy);
                    if (arena.goal_gen[cs] == goal_s || arena.legal_gen[cs] == legal_s) continue;
                    const Cell child{cell.column, cell.row, layer};
                    const Point at = point(child);
                    if (at.x < window_.x0 || at.x > window_.x1 || at.y < window_.y0 || at.y > window_.y1) continue;
                    const Item cprobe = own({ItemKind::track, net_, layer, layer, disc(at, half_at(child) + sag_), 0, {}, 0});
                    if (!within(cprobe.shape, board_.outline, board_.rules.edge_clearance)) continue;
                    world_.conflicts_into(cprobe, arena.scratch, partner_);
                    arena.scratch2.insert(arena.scratch2.end(), arena.scratch.begin(), arena.scratch.end());
                }
            if (std::all_of(arena.scratch2.begin(), arena.scratch2.end(), [&](std::size_t id) { return blockers_.count(id) != 0; })) return;
            if (exact_gang() ? !gang_pierces_safely_cached(point(cell), *vias, alt) : !pierces_safely_cached(probe)) return;
            for (const std::size_t id : found) blockers_.insert(id);
            if (!clashes)
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer == from_layer || layer_to_slot[layer] < 0) continue;
                    const std::uint32_t cs = slot_of(layer, xy);
                    if (arena.goal_gen[cs] != goal_s) open_flat(cs, {cell.column, cell.row, layer});
                }
        };
        const auto settle_pending_flat = [&]() {
            if (strict_corridor || !setup_.need_blockers) return;
            const std::uint32_t settle_s = bump_gen(arena.settle_stamp, arena.settle_gen, xy_size);
            const std::size_t cap = static_cast<std::size_t>(constants::pending_settle_cap.value);
            std::size_t probed = 0;
            for (const FlatPending& pvia : arena.pending) {
                if (pvia.done) continue;
                const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(pvia.slot) % xy_size);
                if (arena.settle_gen[xy] == settle_s) continue;
                arena.settle_gen[xy] = settle_s;
                const Cell cell = decode(pvia.slot);
                note_via_flat(xy, cell, cell.layer);
                if (++probed >= cap) break;
            }
        };
        std::size_t local_opened = 0;
        std::vector<std::pair<Cell, std::uint32_t>> dest_cells;
        while (!arena.heap.empty()) {
            const FlatOpen next = heap_pop();
            if (next.event != 0) {
                FlatPending& pvia = arena.pending[next.event - 1];
                pvia.done = true;
                const Cell vcell = decode(pvia.slot);
                const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(pvia.slot) % xy_size);
                dest_cells.clear();
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer == vcell.layer || layer_to_slot[layer] < 0) continue;
                    const Cell child{vcell.column, vcell.row, layer};
                    const std::uint32_t cs = slot_of(layer, xy);
                    const bool is_goal = arena.goal_gen[cs] == goal_s;
                    if (!is_goal && (!in_corridor(child) || !open_flat(cs, child))) continue;
                    dest_cells.emplace_back(child, cs);
                }
                if (dest_cells.empty()) continue;
                const bool primary_base = gang_side_clear(vcell, false) && via_fits_flat(xy, vcell, false);
                const bool can_alt = exact_gang() && !gang_alt_.empty();
                if (!primary_base && (!can_alt || !gang_side_clear(vcell, true) || !via_fits_flat(xy, vcell, true))) continue;
                std::uint32_t order = 0;
                for (const auto& [child, cs] : dest_cells) {
                    bool use_alt = false;
                    if (!primary_base || !gang_side_clear(child, false)) {
                        if (!can_alt || !gang_side_clear(vcell, true) || !gang_side_clear(child, true) || !via_fits_flat(xy, vcell, true)) continue;
                        use_alt = true;
                    }
                    const std::int64_t cost = pvia.cost + via_ + ref_mismatch_toll(vcell.layer, child.layer, point(vcell)) + crossing_flat(pvia.slot, cs) + drilling_flat(xy, use_alt) + hist_via(vcell) + dam_toll_flat(xy, use_alt);
                    FlatVisit& dst = arena.visits[cs];
                    if (dst.stamp == visit_s && ((dst.flags & flag_closed) != 0 || dst.cost < cost || (dst.cost == cost && dst.written < pvia.serial))) continue;
                    dst = {cost, pvia.slot, visit_s, pvia.serial, static_cast<std::uint8_t>(undirected), 0};
                    heap_push({cost + greed_ * estimate_flat(xy, child) / greed_base, pvia.serial, cs, ++order, 0});
                }
                continue;
            }
            FlatVisit& visit = arena.visits[next.slot];
            if ((visit.flags & flag_closed) != 0) continue;
            visit.flags = static_cast<std::uint8_t>(visit.flags | flag_closed);
            ++opened_;
            if (++local_opened > budget_limit) {
                if (!strict_corridor) exhausted_ = true;
                settle_pending_flat();
                return std::nullopt;
            }
            const std::int64_t here_cost = visit.cost;
            const int here_heading = static_cast<int>(visit.heading);
            const bool here_start = (visit.flags & flag_start) != 0;
            const int via_in_heading = (!here_start && here_heading == undirected) ? static_cast<int>(arena.visits[visit.parent].heading) : undirected;
            const Cell here_cell = decode(next.slot);
            if (arena.goal_gen[next.slot] == goal_s) {
                if (setup_.soft_from != 0) {
                    std::unordered_set<std::uint32_t> landed;
                    for (std::uint32_t s = next.slot;; s = arena.visits[s].parent) {
                        if (arena.visits[s].heading == static_cast<std::uint8_t>(undirected)) landed.insert(static_cast<std::uint32_t>(static_cast<std::size_t>(s) % xy_size));
                        if ((arena.visits[s].flags & flag_start) != 0) break;
                    }
                    for (const FlatPending& pvia : arena.pending) {
                        if (pvia.done) continue;
                        const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(pvia.slot) % xy_size);
                        if (landed.count(xy) != 0) via_fits_flat(xy, decode(pvia.slot), false);
                    }
                }
                return trace_flat(next.slot);
            }
            for (int heading = 0; heading < directions; ++heading) {
                int bend = 0;
                std::int64_t via_rev_cost = 0;
                if (here_heading != undirected) {
                    bend = std::abs(heading - here_heading);
                    bend = std::min(bend, directions - bend);
                    if (bend > sharpest) continue;
                } else if (via_in_heading != undirected) {
                    int via_bend = std::abs(heading - via_in_heading);
                    via_bend = std::min(via_bend, directions - via_bend);
                    if (via_bend == directions / 2) via_rev_cost = single_via_rev_;
                    else if (via_bend > sharpest) bend = via_bend;
                }
                if (here_start && here_heading == undirected && stub_blocks_heading(here_cell, heading)) continue;
                const std::int64_t nc = here_cell.column + step_x[static_cast<std::size_t>(heading)];
                const std::int64_t nr = here_cell.row + step_y[static_cast<std::size_t>(heading)];
                if (!in_bounds(nc, nr)) continue;
                const Cell cell{nc, nr, here_cell.layer};
                const std::uint32_t nxy = xy_of(nc, nr);
                const std::uint32_t ns = slot_of(here_cell.layer, nxy);
                const bool is_goal = arena.goal_gen[ns] == goal_s;
                if (!is_goal) {
                    if (!in_corridor(cell)) continue;
                    if (has_lanes && barred(cell)) continue;
                    if (!open_flat(ns, cell)) continue;
                }
                const bool split_step = (bound_ || (soft_split_active_ && layer_has_split_[here_cell.layer] != 0)) && parts_flat(next.slot, here_cell, ns, cell);
                if (bound_ && split_step) continue;
                const std::int64_t step_len = heading % 2 == 0 ? straight : diagonal;
                const std::int64_t cost = here_cost + step_len + bend * turn_ + via_rev_cost + crossing_flat(next.slot, ns) + stray_flat(cell, step_len) + hist_step(cell, step_len) + xtalk_flat(ns, cell, heading, step_len) + (split_step ? soft_split_cost_ : std::int64_t{0});
                FlatVisit& dst = arena.visits[ns];
                if (dst.stamp == visit_s && ((dst.flags & flag_closed) != 0 || dst.cost <= cost)) continue;
                dst = {cost, next.slot, visit_s, serial, static_cast<std::uint8_t>(heading), 0};
                heap_push({cost + greed_ * estimate_flat(nxy, cell) / greed_base, serial++, ns, 0, 0});
            }
            if (flat_ || setup_.surface || here_start || here_cell.layer < low || here_cell.layer > high) continue;
            const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(next.slot) % xy_size);
            if (arena.drill_gen[xy] != drill_s) {
                if (can_defer_via(here_cell)) {
                    arena.pending.push_back({here_cost, next.slot, serial, false});
                    heap_push({here_cost + via_ + greed_ * estimate_flat(xy, here_cell) / greed_base, serial++, 0, 0, arena.pending.size()});
                    continue;
                }
            }
            dest_cells.clear();
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer == here_cell.layer || layer_to_slot[layer] < 0) continue;
                const Cell cell{here_cell.column, here_cell.row, layer};
                const std::uint32_t cs = slot_of(layer, xy);
                const bool is_goal = arena.goal_gen[cs] == goal_s;
                if (!is_goal && (!in_corridor(cell) || !open_flat(cs, cell))) continue;
                dest_cells.emplace_back(cell, cs);
            }
            if (dest_cells.empty()) continue;
            const bool primary_base = gang_side_clear(here_cell, false) && via_fits_flat(xy, here_cell, false);
            const bool can_alt = exact_gang() && !gang_alt_.empty();
            if (!primary_base && (!can_alt || !gang_side_clear(here_cell, true) || !via_fits_flat(xy, here_cell, true))) continue;
            for (const auto& [cell, cs] : dest_cells) {
                bool use_alt = false;
                if (!primary_base || !gang_side_clear(cell, false)) {
                    if (!can_alt || !gang_side_clear(here_cell, true) || !gang_side_clear(cell, true) || !via_fits_flat(xy, here_cell, true)) continue;
                    use_alt = true;
                }
                const std::int64_t cost = here_cost + via_ + ref_mismatch_toll(here_cell.layer, cell.layer, point(here_cell)) + crossing_flat(next.slot, cs) + drilling_flat(xy, use_alt) + hist_via(here_cell) + dam_toll_flat(xy, use_alt);
                FlatVisit& dst = arena.visits[cs];
                if (dst.stamp == visit_s && ((dst.flags & flag_closed) != 0 || dst.cost <= cost)) continue;
                dst = {cost, next.slot, visit_s, serial, static_cast<std::uint8_t>(undirected), 0};
                heap_push({cost + greed_ * estimate_flat(xy, cell) / greed_base, serial++, cs, 0, 0});
            }
        }
        settle_pending_flat();
        return std::nullopt;
    }

    bool can_run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends, std::int64_t& min_col, std::int64_t& max_col, std::int64_t& min_row, std::int64_t& max_row,
                            std::vector<std::int32_t>& layer_to_slot, std::vector<std::size_t>& slot_to_layer) const {
        if (spine_half_ <= 0) return false;
        layer_to_slot.assign(board_.rules.layers.size(), -1);
        slot_to_layer.clear();
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
            if (setup_.surface && layer != 0 && layer + 1 != board_.rules.layers.size()) continue;
            if (!board_.routable(net_, layer)) continue;
            layer_to_slot[layer] = static_cast<std::int32_t>(slot_to_layer.size());
            slot_to_layer.push_back(layer);
        }
        if (slot_to_layer.empty()) return false;
        min_col = floor_div(window_.x0 - board_.outline.x0, setup_.pitch) - 1;
        max_col = floor_div(window_.x1 - board_.outline.x0, setup_.pitch) + 1;
        min_row = floor_div(window_.y0 - board_.outline.y0, setup_.pitch) - 1;
        max_row = floor_div(window_.y1 - board_.outline.y0, setup_.pitch) + 1;
        for (const Cell& cell : starts) {
            min_col = std::min(min_col, cell.column);
            max_col = std::max(max_col, cell.column);
            min_row = std::min(min_row, cell.row);
            max_row = std::max(max_row, cell.row);
        }
        for (const Cell& cell : ends) {
            min_col = std::min(min_col, cell.column);
            max_col = std::max(max_col, cell.column);
            min_row = std::min(min_row, cell.row);
            max_row = std::max(max_row, cell.row);
        }
        if (max_col < min_col || max_row < min_row) return false;
        const std::uint64_t cols = static_cast<std::uint64_t>(max_col - min_col + 1);
        const std::uint64_t rows = static_cast<std::uint64_t>(max_row - min_row + 1);
        const std::uint64_t slots = cols * rows * static_cast<std::uint64_t>(slot_to_layer.size());
        return slots <= static_cast<std::uint64_t>(constants::spine_flat_limit.value);
    }

    std::optional<Path> run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends) {
        std::int64_t min_col = 0, max_col = 0, min_row = 0, max_row = 0;
        std::vector<std::int32_t> layer_to_slot;
        std::vector<std::size_t> slot_to_layer;
        if (!can_run_spine_flat(starts, ends, min_col, max_col, min_row, max_row, layer_to_slot, slot_to_layer)) return std::nullopt;
        const std::size_t cols = static_cast<std::size_t>(max_col - min_col + 1);
        const std::size_t rows = static_cast<std::size_t>(max_row - min_row + 1);
        const std::size_t xy_size = cols * rows;
        const std::size_t cell_slots = slot_to_layer.size() * xy_size;
        FlatSpineArena& arena = spine_arena;
        const std::uint32_t legal_s = bump_gen(arena.legal_stamp, arena.legal_gen, cell_slots);
        const std::uint32_t paired_s = bump_gen(arena.paired_stamp, arena.paired_gen, cell_slots);
        const std::uint32_t corner_s = bump_gen(arena.corner_stamp, arena.corner_gen, cell_slots);
        const std::uint32_t drill_s = bump_gen(arena.drill_stamp, arena.drill_gen, xy_size);
        const std::uint32_t pdrill_s = bump_gen(arena.pdrill_stamp, arena.pdrill_gen, xy_size);
        const std::uint32_t pending_s = bump_gen(arena.pending_stamp, arena.pending_gen, cell_slots);
        const std::uint32_t gate_s = bump_gen(arena.gate_stamp, arena.gate_gen, cell_slots);
        const std::uint32_t under_s = bound_ ? bump_gen(arena.under_stamp, arena.under_gen, cell_slots) : 0;
        const std::uint32_t xtalk_s = xtalk_active_ ? bump_gen(arena.xtalk_stamp, arena.xtalk_gen, cell_slots) : 0;
        if (arena.legal_val.size() < cell_slots) arena.legal_val.resize(cell_slots, 0);
        if (arena.paired_known.size() < cell_slots) {
            arena.paired_known.resize(cell_slots, 0);
            arena.paired_ok.resize(cell_slots, 0);
        }
        if (arena.corner_known.size() < cell_slots) {
            arena.corner_known.resize(cell_slots, 0);
            arena.corner_ok.resize(cell_slots, 0);
        }
        if (arena.drill_val.size() < xy_size) arena.drill_val.resize(xy_size, 0);
        if (arena.pdrill_known.size() < xy_size) {
            arena.pdrill_known.resize(xy_size, 0);
            arena.pdrill_ok.resize(xy_size, 0);
        }
        if (arena.pending_mask.size() < cell_slots) arena.pending_mask.resize(cell_slots, 0);
        if (arena.gate_val.size() < cell_slots) arena.gate_val.resize(cell_slots, 0);
        if (bound_ && arena.under_val.size() < cell_slots) arena.under_val.resize(cell_slots, 0);
        if (xtalk_active_ && arena.xtalk_val.size() < cell_slots) arena.xtalk_val.resize(cell_slots, {});
        const std::size_t table_min = static_cast<std::size_t>(constants::spine_table_min.value);
        const std::size_t table_scale = static_cast<std::size_t>(constants::spine_table_scale.value);
        const std::size_t load_pct = static_cast<std::size_t>(constants::spine_load_percent.value);
        const std::size_t pct_base = static_cast<std::size_t>(constants::spine_percent_base.value);
        std::size_t active_cap = table_min;
        const std::size_t init_need = starts.size() * table_scale;
        while (active_cap < init_need) active_cap *= 2;
        std::uint32_t table_s = bump_buckets(arena.table_stamp, arena.buckets, active_cap);
        arena.nodes.clear();
        arena.heap.clear();
        arena.pending.clear();
        arena.via_point_cache.clear();
        std::unordered_map<std::uint32_t, std::vector<std::size_t>> soft_flat, soft_drill_flat, soft_drill_alt_flat;
        const std::uint32_t none_node = std::numeric_limits<std::uint32_t>::max();
        const unsigned hash_shift = static_cast<unsigned>(constants::spine_hash_shift.value);
        const std::uint64_t hash_mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
        const auto hash_key = [&](std::uint64_t key) -> std::size_t {
            std::uint64_t h = key;
            h ^= h >> hash_shift;
            h *= hash_mix;
            h ^= h >> (hash_shift / 2);
            h *= hash_mix;
            h ^= h >> hash_shift;
            return static_cast<std::size_t>(h);
        };
        const auto lookup = [&](std::uint64_t key) -> std::uint32_t {
            const std::size_t mask = active_cap - 1;
            std::size_t pos = hash_key(key) & mask;
            while (arena.buckets[pos].stamp == table_s) {
                if (arena.buckets[pos].key == key) return arena.buckets[pos].node;
                pos = (pos + 1) & mask;
            }
            return none_node;
        };
        const auto insert_node = [&](std::uint64_t key, const SpineNode& node) -> std::uint32_t {
            if (arena.nodes.size() * pct_base >= active_cap * load_pct) {
                active_cap *= 2;
                table_s = bump_buckets(arena.table_stamp, arena.buckets, active_cap);
                const std::size_t new_mask = active_cap - 1;
                for (std::uint32_t idx = 0; idx < static_cast<std::uint32_t>(arena.nodes.size()); ++idx) {
                    std::size_t p = hash_key(arena.nodes[idx].key) & new_mask;
                    while (arena.buckets[p].stamp == table_s) p = (p + 1) & new_mask;
                    arena.buckets[p] = {arena.nodes[idx].key, table_s, idx};
                }
            }
            const std::uint32_t id = static_cast<std::uint32_t>(arena.nodes.size());
            arena.nodes.push_back(node);
            const std::size_t mask = active_cap - 1;
            std::size_t pos = hash_key(key) & mask;
            while (arena.buckets[pos].stamp == table_s) pos = (pos + 1) & mask;
            arena.buckets[pos] = {key, table_s, id};
            return id;
        };
        const auto in_bounds = [&](std::int64_t column, std::int64_t row) { return column >= min_col && column <= max_col && row >= min_row && row <= max_row; };
        const auto xy_of = [&](std::int64_t column, std::int64_t row) -> std::uint32_t {
            return static_cast<std::uint32_t>(static_cast<std::size_t>(row - min_row) * cols + static_cast<std::size_t>(column - min_col));
        };
        const auto slot_of = [&](std::size_t layer, std::uint32_t xy) -> std::uint32_t {
            return static_cast<std::uint32_t>(static_cast<std::size_t>(layer_to_slot[layer]) * xy_size + static_cast<std::size_t>(xy));
        };
        const auto decode = [&](std::uint32_t slot) -> Cell {
            const std::size_t ls = static_cast<std::size_t>(slot) / xy_size;
            const std::size_t xy = static_cast<std::size_t>(slot) % xy_size;
            return Cell{min_col + static_cast<std::int64_t>(xy % cols), min_row + static_cast<std::int64_t>(xy / cols), slot_to_layer[ls]};
        };
        const auto pack_key = [&](std::uint32_t slot, int side, int turned) -> std::uint64_t {
            const std::uint64_t sided = (static_cast<std::uint64_t>(slot) << 2) | static_cast<std::uint64_t>(side == 0 ? 0 : side > 0 ? 1 : 2);
            return sided * static_cast<std::uint64_t>(2 * directions) + static_cast<std::uint64_t>(turned);
        };
        const auto set_gate = [&](std::uint32_t s, std::uint8_t bit) {
            if (arena.gate_gen[s] != gate_s) {
                arena.gate_gen[s] = gate_s;
                arena.gate_val[s] = bit;
            } else {
                arena.gate_val[s] = static_cast<std::uint8_t>(arena.gate_val[s] | bit);
            }
        };
        for (const Cell& cell : starts) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            if (gated_starts_.count(cell_key(cell)) != 0) set_gate(slot_of(cell.layer, xy_of(cell.column, cell.row)), gate_start);
        }
        std::vector<std::uint8_t> goal_has_layer(board_.rules.layers.size(), 0);
        for (const Cell& cell : ends) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            goal_has_layer[cell.layer] = 1;
            const std::uint32_t s = slot_of(cell.layer, xy_of(cell.column, cell.row));
            set_gate(s, gate_goal);
            if (gated_ends_.count(cell_key(cell)) != 0) set_gate(s, gate_end);
        }
        const bool has_way = setup_.guide != nullptr && way_ != nullptr && !way_->empty();
        std::size_t guide_cells = 0;
        if (has_way) {
            const GlobalGuide& g = *setup_.guide;
            std::size_t g_slots = 0;
            for (const std::int32_t s : g.slot_of)
                if (s >= 0) g_slots = std::max(g_slots, static_cast<std::size_t>(s) + 1);
            guide_cells = g_slots * g.rows * g.columns;
            arena.way_mask.assign(guide_cells, 0);
            for (const std::uint32_t node : *way_)
                if (node < guide_cells) arena.way_mask[node] = 1;
        }
        const auto stray_spine = [&](const Cell& cell, std::int64_t length) -> std::int64_t {
            if (!has_way) return 0;
            const auto node = setup_.guide->node_of(point(cell), cell.layer);
            if (!node || (*node < guide_cells && arena.way_mask[*node] != 0)) return 0;
            return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
        };
        const auto xtalk_spine = [&](std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) -> std::int64_t {
            if (!xtalk_active_) return 0;
            if (arena.xtalk_gen[slot] != xtalk_s) {
                arena.xtalk_gen[slot] = xtalk_s;
                arena.xtalk_val[slot] = world_.xtalk_axes(cell.layer, point(cell), net_, partner_, xtalk_coplanar_, xtalk_broadside_);
            }
            return xtalk_cost(arena.xtalk_val[slot], heading, length);
        };
        const auto under_spine = [&](std::uint32_t slot, const Cell& cell) -> int {
            if (arena.under_gen[slot] == under_s) return arena.under_val[slot];
            const int ground = world_.ground_under(cell.layer, point(cell));
            arena.under_gen[slot] = under_s;
            arena.under_val[slot] = ground;
            return ground;
        };
        const auto parts_spine = [&](std::uint32_t from_slot, const Cell& from, std::uint32_t to_slot, const Cell& to) -> bool {
            const std::optional<std::size_t> ref = world_.ref_layer(to.layer);
            if (!ref || board_.rules.layers[*ref].regions.empty()) return false;
            const int before = under_spine(from_slot, from), after = under_spine(to_slot, to);
            if (before > 0 && after == 0) return !world_.gap_holds(to.layer, point(to), net_);
            if (before > 0 ? after != before : before < 0 && after < 0) return true;
            if (before > 0) {
                const Point p0 = point(from), p1 = point(to);
                const Nm pad = (spine_half_ > 0 && pair_offset_ > 0) ? (pair_offset_ + 1) : 0;
                const Box seg_box{std::min(p0.x, p1.x) - pad, std::min(p0.y, p1.y) - pad, std::max(p0.x, p1.x) + pad, std::max(p0.y, p1.y) + pad};
                if (world_.plane_box_uniform(to.layer, seg_box, before)) return false;
                const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
                const int middle = world_.ground_under(to.layer, mid);
                if (middle == 0 ? !world_.gap_holds(to.layer, mid, net_) : middle != before) return true;
                if (spine_half_ > 0 && pair_offset_ > 0) {
                    const double span = length_of(p0, p1);
                    if (span > 0) {
                        const Nm ox = static_cast<Nm>(std::llround(-static_cast<double>(p1.y - p0.y) / span * static_cast<double>(pair_offset_)));
                        const Nm oy = static_cast<Nm>(std::llround(static_cast<double>(p1.x - p0.x) / span * static_cast<double>(pair_offset_)));
                        for (const Point base : {mid, p1})
                            for (const Nm s : {Nm{-1}, Nm{1}}) {
                                const Point probe{base.x + s * ox, base.y + s * oy};
                                const int g = world_.ground_under(to.layer, probe);
                                if (g == 0 ? !world_.gap_holds(to.layer, probe, net_) : g != before) return true;
                            }
                    }
                }
            }
            return false;
        };
        const auto open_spine = [&](std::uint32_t slot, const Cell& cell) -> bool {
            if (arena.legal_gen[slot] == legal_s) return (arena.legal_val[slot] & val_free) != 0;
            const Point at = point(cell);
            std::uint8_t val = 0;
            if (at.x >= window_.x0 && at.x <= window_.x1 && at.y >= window_.y0 && at.y <= window_.y1) {
                const Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
                if (within(probe.shape, board_.outline, board_.rules.edge_clearance)) {
                    if (setup_.soft_from == 0) {
                        std::size_t blocker = 0;
                        if (!world_.first_conflict_ignoring(probe, partner_, &blocker)) {
                            if (!shunned(probe)) val = val_free;
                        } else {
                            blockers_.insert(blocker);
                        }
                    } else {
                        world_.conflicts_into(probe, arena.scratch, partner_);
                        if (arena.scratch.empty()) {
                            if (!shunned(probe)) val = val_free;
                        } else {
                            for (const std::size_t id : arena.scratch) blockers_.insert(id);
                            if (soft(arena.scratch) && !shunned(probe)) {
                                val = static_cast<std::uint8_t>(val_free | val_soft);
                                soft_flat[slot] = arena.scratch;
                            }
                        }
                    }
                }
            }
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = val;
            return (val & val_free) != 0;
        };
        const auto crossing_spine = [&](std::uint32_t from_slot, std::uint32_t to_slot) -> std::int64_t {
            if (arena.legal_gen[to_slot] != legal_s || (arena.legal_val[to_slot] & val_soft) == 0) return 0;
            const auto found = soft_flat.find(to_slot);
            if (found == soft_flat.end()) return 0;
            if (arena.legal_gen[from_slot] != legal_s || (arena.legal_val[from_slot] & val_soft) == 0) return ride_ + toll(found->second, nullptr);
            const auto before = soft_flat.find(from_slot);
            return ride_ + toll(found->second, before == soft_flat.end() ? nullptr : &before->second);
        };
        const auto pair_clear_spine = [&](std::uint32_t slot, const Cell& cell, int heading, int side) -> bool {
            const std::uint16_t bit = static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading) * 2u + (side > 0 ? 1u : 0u)));
            if (arena.paired_gen[slot] != paired_s) {
                arena.paired_gen[slot] = paired_s;
                arena.paired_known[slot] = 0;
                arena.paired_ok[slot] = 0;
            } else if ((arena.paired_known[slot] & bit) != 0) {
                return (arena.paired_ok[slot] & bit) != 0;
            }
            const Point at = point(cell);
            bool clear = true;
            for (const int which : {1, -1}) {
                const double by = static_cast<double>(side * which) * static_cast<double>(pair_offset_);
                const Point centre = beside(at, heading, by);
                const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
                if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) {
                    clear = false;
                    break;
                }
            }
            arena.paired_known[slot] = static_cast<std::uint16_t>(arena.paired_known[slot] | bit);
            if (clear) arena.paired_ok[slot] = static_cast<std::uint16_t>(arena.paired_ok[slot] | bit);
            return clear;
        };
        const auto corner_clear_spine = [&](std::uint32_t slot, const Cell& cell, int from, int to, int side) -> bool {
            const int diff = (to - from + directions) % directions;
            const unsigned d_idx = diff == 1 ? 0u : diff == 2 ? 1u : diff == directions - 1 ? 2u : (2u + 1u);
            const unsigned shift = (static_cast<unsigned>(from) * 2u + (side > 0 ? 1u : 0u)) * (2u + 2u) + d_idx;
            const std::uint64_t bit = std::uint64_t{1} << shift;
            if (arena.corner_gen[slot] != corner_s) {
                arena.corner_gen[slot] = corner_s;
                arena.corner_known[slot] = 0;
                arena.corner_ok[slot] = 0;
            } else if ((arena.corner_known[slot] & bit) != 0) {
                return (arena.corner_ok[slot] & bit) != 0;
            }
            const Point at = point(cell), origin{0, 0};
            const Point before = beside(origin, from, static_cast<double>(pair_offset_)), after = beside(origin, to, static_cast<double>(pair_offset_));
            const double reach = static_cast<double>(pair_offset_) * static_cast<double>(pair_offset_);
            const double scale = reach / (reach + static_cast<double>(before.x) * static_cast<double>(after.x) + static_cast<double>(before.y) * static_cast<double>(after.y));
            bool clear = true;
            for (const int which : {1, -1}) {
                const double by = static_cast<double>(side * which) * scale;
                const Point centre{at.x + static_cast<Nm>(std::llround(static_cast<double>(before.x + after.x) * by)),
                                   at.y + static_cast<Nm>(std::llround(static_cast<double>(before.y + after.y) * by))};
                const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
                if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) {
                    clear = false;
                    break;
                }
            }
            arena.corner_known[slot] |= bit;
            if (clear) arena.corner_ok[slot] |= bit;
            return clear;
        };
        const auto via_fits_spine = [&](std::uint32_t xy, const Cell& cell) -> bool {
            if (arena.drill_gen[xy] == drill_s) return (arena.drill_val[xy] & val_free) != 0;
            std::vector<std::size_t> found;
            const std::uint8_t val = evaluate_via_cell(cell, found);
            if ((val & val_soft) != 0) soft_drill_flat[xy] = std::move(found);
            arena.drill_gen[xy] = drill_s;
            arena.drill_val[xy] = val;
            return (val & val_free) != 0;
        };
        const auto dam_toll_spine = [&](std::uint32_t xy) -> std::int64_t {
            return arena.drill_gen[xy] == drill_s && (arena.drill_val[xy] & val_tight_dam) != 0 ? pad_dam_toll_ : 0;
        };
        const auto via_point_ok = [&](Point pt, int which) -> bool {
            const SpineViaPointKey key{pt.x, pt.y, which > 0 ? 1 : 0};
            std::uint8_t& cached = arena.via_point_cache[key];
            if (cached != 0) return cached == 2;
            const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
            const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
            const Item probe = via(board_, which > 0 ? net_ : partner_, pt);
            const bool ok = within(probe.shape, board_.outline, board_.rules.edge_clearance) && !in_lane(probe) && world_.clear_of(probe) &&
                            world_.has_pad_mask_dam(probe, mask_dam, vip_inset) && world_.via_connects_plane(probe);
            cached = ok ? 2 : 1;
            return ok;
        };
        const auto pair_drills_spine = [&](std::uint32_t xy, const Cell& hub, int heading, int side) -> bool {
            const std::uint16_t bit = static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading) * 2u + (side > 0 ? 1u : 0u)));
            if (arena.pdrill_gen[xy] != pdrill_s) {
                arena.pdrill_gen[xy] = pdrill_s;
                arena.pdrill_known[xy] = 0;
                arena.pdrill_ok[xy] = 0;
            } else if ((arena.pdrill_known[xy] & bit) != 0) {
                return (arena.pdrill_ok[xy] & bit) != 0;
            }
            const Point at = point(hub);
            const double apart_first = static_cast<double>(side) * static_cast<double>(pair_apart_) / 2;
            const Point first_pt = beside(at, heading, apart_first);
            const Point second_pt = beside(at, heading, -apart_first);
            const bool points_ok = via_point_ok(first_pt, 1) && via_point_ok(second_pt, -1);
            const bool pierce_ok = points_ok && pair_pierces_safely_cached(via(board_, net_, first_pt), via(board_, partner_, second_pt));
            const bool clear = points_ok && pierce_ok;
            arena.pdrill_known[xy] = static_cast<std::uint16_t>(arena.pdrill_known[xy] | bit);
            if (clear) arena.pdrill_ok[xy] = static_cast<std::uint16_t>(arena.pdrill_ok[xy] | bit);
            if (points_ok && !pierce_ok && !net_on_plane_ && !partner_on_plane_) {
                const int opp_heading = (heading + directions / 2) % directions;
                const std::uint16_t opp_bit = static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(opp_heading) * 2u + (-side > 0 ? 1u : 0u)));
                arena.pdrill_known[xy] = static_cast<std::uint16_t>(arena.pdrill_known[xy] | opp_bit);
            }
            return clear;
        };
        const auto clear_of_drills_spine = [&](const Cell& cell, int heading, int side, const SpineNode& from) -> bool {
            const Point at = point(cell);
            const double reach = static_cast<double>(side) * static_cast<double>(pair_offset_);
            return length_of(beside(at, heading, reach), from.second_drill) >= static_cast<double>(pair_keep_) &&
                   length_of(beside(at, heading, -reach), from.first_drill) >= static_cast<double>(pair_keep_);
        };
        const std::size_t layer_count = board_.rules.layers.size();
        std::vector<std::int64_t> off_layer_rank(layer_count, 0);
        std::int64_t next_rank = 1;
        for (std::size_t l = 1; l + 1 < layer_count; ++l) {
            if (layer_to_slot[l] >= 0 && goal_has_layer[l] == 0) off_layer_rank[l] = next_rank++;
        }
        if (layer_count > 1 && layer_to_slot[layer_count - 1] >= 0 && goal_has_layer[layer_count - 1] == 0) {
            off_layer_rank[layer_count - 1] = next_rank++;
        }
        if (layer_count > 0 && layer_to_slot[0] >= 0 && goal_has_layer[0] == 0) {
            off_layer_rank[0] = next_rank++;
        }
        const std::int64_t flip_turn_cost = (2 + static_cast<std::int64_t>(pair_via_flip_extra_turns.value)) * turn_;
        const auto estimate_planar = [&](std::int64_t col, std::int64_t row) -> std::int64_t {
            const Point at{board_.outline.x0 + col * setup_.pitch, board_.outline.y0 + row * setup_.pitch};
            const std::int64_t dx = std::abs(at.x - end_to_.x) / setup_.pitch;
            const std::int64_t dy = std::abs(at.y - end_to_.y) / setup_.pitch;
            return straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
        };
        const auto wrong_polarity = [&](Point gp, int side) -> bool {
            if (!oriented_ || !tolled_ends_ || side == 0) return false;
            const Nm dx = end_to_.x - gp.x;
            const Nm dy = end_to_.y - gp.y;
            const __int128 cross = static_cast<__int128>(dx) * static_cast<__int128>(far_axis_.y) -
                                   static_cast<__int128>(dy) * static_cast<__int128>(far_axis_.x);
            const int approach_sign = cross > 0 ? 1 : cross < 0 ? -1 : 0;
            return approach_sign != 0 && approach_sign != side;
        };
        const auto spine_extra_lb = [&](std::size_t layer, Point gp, int side) -> std::int64_t {
            if (goal_has_layer[layer] == 0) return wrong_polarity(gp, side) ? flip_turn_cost : std::int64_t{0};
            if (length_of(gp, end_to_) > static_cast<double>(spine_run_ + setup_.pitch * 2) && wrong_polarity(gp, side)) {
                return std::min(via_, flip_turn_cost);
            }
            return 0;
        };
        const auto layer_tie_bias = [&](std::size_t layer) -> std::int64_t {
            if (goal_has_layer[layer] != 0) return 0;
            return off_layer_rank[layer];
        };
        const auto spine_f = [&](std::int64_t cost, const Cell& cell, int side) -> std::int64_t {
            return cost + greed_ * estimate_planar(cell.column, cell.row) / greed_base +
                   spine_extra_lb(cell.layer, point(cell), side) + layer_tie_bias(cell.layer);
        };
        struct ViaTurn {
            int delta = 0;
            bool flip = false;
        };
        constexpr std::array via_turns{
            ViaTurn{0, false}, ViaTurn{1, false}, ViaTurn{-1, false},
            ViaTurn{2, false}, ViaTurn{-2, false}, ViaTurn{2, true}, ViaTurn{-2, true}
        };
        const auto pending_bit = [](int heading, int side) -> std::uint16_t {
            return static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading & (directions - 1)) * 2u + (side > 0 ? 1u : 0u)));
        };
        const auto trace_spine = [&](std::uint32_t end_node) -> Path {
            Path path;
            std::vector<std::uint32_t> chain;
            for (std::uint32_t idx = end_node;; idx = arena.nodes[idx].parent) {
                chain.push_back(idx);
                if ((arena.nodes[idx].flags & flag_start) != 0) break;
            }
            for (const std::uint32_t idx : chain) {
                const SpineNode& node = arena.nodes[idx];
                if (arena.legal_gen[node.slot] == legal_s && (arena.legal_val[node.slot] & val_soft) != 0) {
                    const auto found = soft_flat.find(node.slot);
                    if (found != soft_flat.end())
                        for (const std::size_t id : found->second)
                            if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
                }
                if ((node.flags & flag_jumped) != 0) {
                    const std::uint32_t hxy = static_cast<std::uint32_t>(static_cast<std::size_t>(node.hub_slot) % xy_size);
                    if (arena.drill_gen[hxy] == drill_s && (arena.drill_val[hxy] & val_soft) != 0) {
                        const auto found = soft_drill_flat.find(hxy);
                        if (found != soft_drill_flat.end())
                            for (const std::size_t id : found->second)
                                if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
                    }
                }
            }
            std::reverse(chain.begin(), chain.end());
            std::vector<Cell> cells;
            cells.reserve(chain.size());
            for (const std::uint32_t idx : chain) cells.push_back(decode(arena.nodes[idx].slot));
            std::size_t from = 0;
            const auto flush = [&](std::size_t to) {
                if (to == from) return;
                const Point a = point(cells[from]), b = point(cells[to]);
                Nm half = halves_[cells[from].layer];
                for (std::size_t step = from; step <= to; ++step) half = std::min(half, half_at(cells[step]));
                path.items.push_back(own({ItemKind::track, net_, cells[from].layer, cells[from].layer, capsule(a, b, half), 0, {}, 0}));
                path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
                path.length += length_of(a, b);
                from = to;
            };
            for (std::size_t index = 1; index < chain.size(); ++index) {
                const SpineNode& cur = arena.nodes[chain[index]];
                if (cells[index].layer != cells[index - 1].layer) {
                    flush(index - 1);
                    if ((cur.flags & flag_jumped) != 0) {
                        const Point before = point(cells[index - 1]), hub = point(decode(cur.hub_slot)), after = point(cells[index]);
                        path.items.push_back(own({ItemKind::track, net_, cells[index - 1].layer, cells[index - 1].layer, capsule(before, hub, half_at(cells[index - 1])), 0, {}, 0}));
                        Item v = own(via(board_, net_, hub));
                        if ((cur.flags & flag_flipped) != 0) v.guard = 1;
                        path.items.push_back(v);
                        path.items.push_back(own({ItemKind::track, net_, cells[index].layer, cells[index].layer, capsule(hub, after, half_at(cells[index])), 0, {}, 0}));
                        path.length += length_of(before, hub) + length_of(hub, after);
                    } else {
                        path.items.push_back(own(via(board_, net_, point(cells[index]))));
                    }
                    ++path.vias;
                    from = index;
                    continue;
                }
                if (index + 1 < chain.size() && cells[index + 1].layer == cells[index].layer &&
                    arena.nodes[chain[index + 1]].heading == cur.heading &&
                    half_at(cells[index + 1]) == half_at(cells[index]) && half_at(cells[index]) == half_at(cells[index - 1]))
                    continue;
                flush(index);
            }
            return path;
        };
        const auto heap_push = [&](const SpineOpen& item) { heap4_push(arena.heap, item); };
        const auto heap_pop = [&]() -> SpineOpen { return heap4_pop(arena.heap); };
        std::uint64_t serial = 0;
        std::vector<Cell> sound;
        for (const Cell& cell : starts) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            const std::uint32_t s = slot_of(cell.layer, xy_of(cell.column, cell.row));
            if (open_spine(s, cell)) sound.push_back(cell);
        }
        for (const Cell& cell : sound.empty() ? starts : sound) {
            if (cell.layer >= layer_to_slot.size() || layer_to_slot[cell.layer] < 0 || !in_bounds(cell.column, cell.row)) continue;
            const std::uint32_t s = slot_of(cell.layer, xy_of(cell.column, cell.row));
            const std::uint64_t skey = pack_key(s, 0, turned_at(cell, undirected));
            if (lookup(skey) != none_node) continue;
            if (arena.legal_gen[s] != legal_s) {
                arena.legal_gen[s] = legal_s;
                arena.legal_val[s] = val_free;
            } else {
                arena.legal_val[s] = static_cast<std::uint8_t>(arena.legal_val[s] | val_free);
            }
            const std::int64_t cost = end_toll(cell, end_from_);
            SpineNode first;
            first.key = skey;
            first.cost = cost;
            first.written = serial;
            first.slot = s;
            first.heading = static_cast<std::uint8_t>(undirected);
            first.flags = flag_start;
            const std::uint32_t id = insert_node(skey, first);
            arena.nodes[id].parent = id;
            heap_push({spine_f(cost, cell, 0), serial++, id, 0, 0});
        }
        const std::pair<std::size_t, std::size_t> layers = *span();
        const std::size_t low = layers.first, high = layers.second;
        const bool has_lanes = !lanes_.empty();
        std::optional<Path> best;
        std::int64_t best_cost = 0;
        std::size_t pending_opened = 0;
        while (!arena.heap.empty()) {
            const SpineOpen peek = arena.heap.front();
            if (best && peek.estimate >= best_cost) return best;
            const SpineOpen next = heap_pop();
            if (next.event != 0) {
                const SpinePending pvia = arena.pending[next.event - 1];
                const SpineNode here = arena.nodes[pvia.node];
                const Cell here_cell = decode(here.slot);
                const int here_heading = static_cast<int>(here.heading);
                const bool here_drilled = (here.flags & flag_drilled) != 0;
                const int here_side = static_cast<int>(here.side);
                const std::uint32_t hub_xy = pvia.hub_xy;
                const std::uint32_t hub_slot = pvia.hub_slot;
                const std::uint16_t pbit = pending_bit(here_heading, here_side);
                if (arena.pending_gen[hub_slot] == pending_s && (arena.pending_mask[hub_slot] & pbit) != 0) continue;
                const std::int64_t run_steps = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
                const std::size_t way = static_cast<std::size_t>(here_heading);
                const std::int64_t hc = here_cell.column + run_steps * step_x[way];
                const std::int64_t hr = here_cell.row + run_steps * step_y[way];
                const Cell hub{hc, hr, here_cell.layer};
                bool clear = true;
                for (std::int64_t step = 1; clear && step <= run_steps; ++step) {
                    const std::int64_t sc = here_cell.column + step * step_x[way];
                    const std::int64_t sr = here_cell.row + step * step_y[way];
                    if (!in_bounds(sc, sr)) {
                        clear = false;
                        break;
                    }
                    const Cell scell{sc, sr, here_cell.layer};
                    const std::uint32_t sslot = slot_of(here_cell.layer, xy_of(sc, sr));
                    clear = open_spine(sslot, scell) && (!has_lanes || !barred(scell)) && (!oriented_ || pair_clear_spine(sslot, scell, here_heading, here_side)) &&
                            !(bound_ && parts_spine(here.slot, here_cell, sslot, scell));
                }
                if (!clear) continue;
                bool any_dest_open = false;
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer == here_cell.layer || layer_to_slot[layer] < 0) continue;
                    const Cell hub_on{hub.column, hub.row, layer};
                    if (open_spine(slot_of(layer, hub_xy), hub_on) && (!has_lanes || !barred(hub_on))) {
                        any_dest_open = true;
                        break;
                    }
                }
                if (!any_dest_open) continue;
                if (++pending_opened > setup_.budget) {
                    exhausted_ = !best;
                    return best;
                }
                const auto mark_pending = [&]() {
                    if (arena.pending_gen[hub_slot] != pending_s) {
                        arena.pending_gen[hub_slot] = pending_s;
                        arena.pending_mask[hub_slot] = 0;
                    }
                    arena.pending_mask[hub_slot] = static_cast<std::uint16_t>(arena.pending_mask[hub_slot] | pbit);
                };
                if (!via_fits_spine(hub_xy, hub)) continue;
                const std::int64_t hop_penalty = (here_drilled && here.since_via < min_hop_cost_) ? via_ : 0;
                const std::int64_t hub_dam = dam_toll_spine(hub_xy);
                const std::int64_t leg_in = run_steps * (here_heading % 2 == 0 ? straight : diagonal);
                const Point hub_pt = point(hub);
                const std::size_t layer_span = high - low + 1;
                if (arena.dest_hub_open.size() < layer_span) {
                    arena.dest_hub_open.resize(layer_span, 0);
                    arena.dest_ref_toll.resize(layer_span, 0);
                }
                for (std::size_t layer = low; layer <= high; ++layer) {
                    const std::size_t li = layer - low;
                    if (layer == here_cell.layer || layer_to_slot[layer] < 0) {
                        arena.dest_hub_open[li] = 0;
                        continue;
                    }
                    const Cell hub_on{hub.column, hub.row, layer};
                    const std::uint32_t hub_on_slot = slot_of(layer, hub_xy);
                    const bool hub_open = open_spine(hub_on_slot, hub_on) && (!has_lanes || !barred(hub_on));
                    arena.dest_hub_open[li] = hub_open ? 1 : 0;
                    if (hub_open) arena.dest_ref_toll[li] = ref_mismatch_toll(here_cell.layer, layer, hub_pt);
                }
                const double apart_d = static_cast<double>(here_side) * static_cast<double>(pair_apart_) / 2;
                std::uint32_t order = 0;
                std::array<std::int8_t, directions> pdrill_local;
                pdrill_local.fill(-1);
                bool layer_blocked = false;
                for (const ViaTurn vt : via_turns) {
                    const int delta = vt.delta;
                    if ((delta != 0 || vt.flip) && !oriented_) continue;
                    const int out = (here_heading + delta + directions) % directions;
                    const std::size_t leave = static_cast<std::size_t>(out);
                    const std::int64_t lc = hub.column + run_steps * step_x[leave];
                    const std::int64_t lr = hub.row + run_steps * step_y[leave];
                    if (!in_bounds(lc, lr)) continue;
                    const int side = vt.flip ? -here_side : here_side;
                    const int via_h = (delta == 2 || delta == -2) ? (here_heading + (vt.flip ? -delta : delta) / 2 + directions) % directions : here_heading;
                    const Point first_via = beside(hub_pt, via_h, apart_d), second_via = beside(hub_pt, via_h, -apart_d);
                    if (here_drilled && (length_of(first_via, here.first_drill) < static_cast<double>(pair_apart_) || length_of(first_via, here.second_drill) < static_cast<double>(pair_apart_) ||
                                         length_of(second_via, here.first_drill) < static_cast<double>(pair_apart_) || length_of(second_via, here.second_drill) < static_cast<double>(pair_apart_))) {
                        layer_blocked = true;
                        continue;
                    }
                    const int turn_steps = std::abs(delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
                    const std::int64_t leg_out = run_steps * (out % 2 == 0 ? straight : diagonal);
                    const std::int64_t cost = here.cost + via_ + hop_penalty + leg_in + leg_out + turn_steps * turn_ + hub_dam;
                    const std::int64_t planar_est = estimate_planar(lc, lr);
                    if (best && cost + greed_ * planar_est / greed_base >= best_cost) continue;
                    std::int8_t& pd = pdrill_local[static_cast<std::size_t>(via_h)];
                    if (pd < 0) pd = pair_drills_spine(hub_xy, hub, via_h, here_side) ? 1 : 0;
                    if (pd == 0) continue;
                    if (bound_) {
                        const double off = static_cast<double>(here_side) * static_cast<double>(pair_offset_);
                        if (!bound_segment_clear(beside(hub_pt, here_heading, off), first_via, here_cell.layer) ||
                            !bound_segment_clear(beside(hub_pt, here_heading, -off), second_via, here_cell.layer)) {
                            layer_blocked = true;
                            continue;
                        }
                    }
                    const std::uint32_t land_xy = xy_of(lc, lr);
                    const std::uint8_t jump_flags = static_cast<std::uint8_t>(flag_jumped | flag_drilled | (vt.flip ? flag_flipped : 0));
                    for (std::size_t layer = low; layer <= high; ++layer) {
                        const std::size_t li = layer - low;
                        if (arena.dest_hub_open[li] == 0) continue;
                        const std::int64_t ref_toll = arena.dest_ref_toll[li];
                        const std::int64_t layer_cost = cost + ref_toll;
                        const Cell landing{lc, lr, layer};
                        if (best && layer_cost + greed_ * planar_est / greed_base >= best_cost) continue;
                        const std::int64_t layer_f = spine_f(layer_cost, landing, side);
                        const std::uint32_t land_slot = slot_of(layer, land_xy);
                        const std::uint64_t skey = pack_key(land_slot, side, turned_at(landing, out));
                        const std::uint32_t existing = lookup(skey);
                        if (existing != none_node) {
                            const SpineNode& dst = arena.nodes[existing];
                            if ((dst.flags & flag_closed) != 0 || dst.cost < layer_cost || (dst.cost == layer_cost && dst.written <= pvia.serial)) continue;
                        }
                        if (!open_spine(land_slot, landing)) continue;
                        if (bound_) {
                            const double out_off = static_cast<double>(side) * static_cast<double>(pair_offset_);
                            if (!bound_segment_clear(first_via, beside(hub_pt, out, out_off), layer) ||
                                !bound_segment_clear(second_via, beside(hub_pt, out, -out_off), layer))
                                continue;
                        }
                        Cell prev{hub.column, hub.row, layer};
                        std::uint32_t prev_slot = slot_of(layer, hub_xy);
                        if (oriented_ && !pair_clear_spine(prev_slot, prev, out, side)) continue;
                        bool passes = true;
                        for (std::int64_t step = 1; passes && step <= run_steps; ++step) {
                            const std::int64_t sc = hub.column + step * step_x[leave];
                            const std::int64_t sr = hub.row + step * step_y[leave];
                            if (!in_bounds(sc, sr)) {
                                passes = false;
                                break;
                            }
                            const Cell cell{sc, sr, layer};
                            const std::uint32_t sslot = slot_of(layer, xy_of(sc, sr));
                            passes = open_spine(sslot, cell) && (!has_lanes || !barred(cell)) && (!oriented_ || pair_clear_spine(sslot, cell, out, side)) &&
                                     !(bound_ && parts_spine(prev_slot, prev, sslot, cell));
                            prev = cell;
                            prev_slot = sslot;
                        }
                        if (!passes) continue;
                        if (existing != none_node) {
                            SpineNode& dst = arena.nodes[existing];
                            dst.cost = layer_cost;
                            dst.written = pvia.serial;
                            dst.parent = pvia.node;
                            dst.heading = static_cast<std::uint8_t>(out);
                            dst.side = static_cast<std::int8_t>(side);
                            dst.hub_slot = hub_slot;
                            dst.straight_steps = delta == 0 ? here.straight_steps + 2 * run_steps : run_steps;
                            dst.since_via = leg_out;
                            dst.first_drill = first_via;
                            dst.second_drill = second_via;
                            dst.flags = jump_flags;
                            heap_push({layer_f, pvia.serial, existing, ++order, 0});
                        } else {
                            SpineNode fresh;
                            fresh.key = skey;
                            fresh.cost = layer_cost;
                            fresh.written = pvia.serial;
                            fresh.parent = pvia.node;
                            fresh.slot = land_slot;
                            fresh.heading = static_cast<std::uint8_t>(out);
                            fresh.side = static_cast<std::int8_t>(side);
                            fresh.hub_slot = hub_slot;
                            fresh.straight_steps = delta == 0 ? here.straight_steps + 2 * run_steps : run_steps;
                            fresh.since_via = leg_out;
                            fresh.first_drill = first_via;
                            fresh.second_drill = second_via;
                            fresh.flags = jump_flags;
                            const std::uint32_t id = insert_node(skey, fresh);
                            heap_push({layer_f, pvia.serial, id, ++order, 0});
                        }
                    }
                }
                if (!layer_blocked && hop_penalty == 0) mark_pending();
                continue;
            }
            SpineNode& visit = arena.nodes[next.node];
            if ((visit.flags & flag_closed) != 0) continue;
            visit.flags = static_cast<std::uint8_t>(visit.flags | flag_closed);
            if (++opened_ > setup_.budget) {
                exhausted_ = !best;
                return best;
            }
            const SpineNode here = visit;
            const Cell here_cell = decode(here.slot);
            const int here_heading = static_cast<int>(here.heading);
            const bool here_start = (here.flags & flag_start) != 0;
            const bool here_drilled = (here.flags & flag_drilled) != 0;
            const std::uint8_t here_gate = arena.gate_gen[here.slot] == gate_s ? arena.gate_val[here.slot] : 0;
            const auto arriving_ok = [&]() {
                if (!oriented_) return true;
                if ((here_gate & gate_end) == 0 && end_heading_ != undirected) {
                    int diff = std::abs(here_heading - end_heading_);
                    diff = std::min(diff, directions - diff);
                    if (diff > sharpest) return false;
                }
                if (!tolled_ends_ || (here_gate & gate_end) != 0) return true;
                const Point gp = point(here_cell);
                if (length_of(gp, end_to_) < static_cast<double>(setup_.pitch)) return true;
                const std::size_t h = static_cast<std::size_t>(here_heading);
                return static_cast<Nm>(step_x[h]) * (end_to_.x - gp.x) + static_cast<Nm>(step_y[h]) * (end_to_.y - gp.y) >= 0;
            };
            if ((here_gate & gate_goal) != 0 &&
                (!oriented_ || (here_heading != undirected && here.side != 0 && here.straight_steps >= least_run_ &&
                                facing(here_heading, far_axis_) == static_cast<int>(here.side) &&
                                ((here_gate & gate_end) == 0 ? arriving_ok() : here_heading == end_heading_)))) {
                if (!tolled_ends_) return trace_spine(next.node);
                const std::int64_t cost = here.cost + end_toll(here_cell, end_to_);
                if (!best || cost < best_cost) {
                    crossed_.clear();
                    best = trace_spine(next.node);
                    best_cost = cost;
                }
            }
            for (int heading = 0; heading < directions; ++heading) {
                int bend = 0;
                if (here_heading != undirected) {
                    bend = std::abs(heading - here_heading);
                    bend = std::min(bend, directions - bend);
                    if (bend > sharpest) continue;
                    if (bend > 0 && here.straight_steps < least_run_) continue;
                }
                if (here_start) {
                    if ((here_gate & gate_start) != 0) {
                        if (heading != start_heading_) continue;
                    } else {
                        if (oriented_ && start_heading_ != undirected) {
                            int diff = std::abs(heading - start_heading_);
                            diff = std::min(diff, directions - diff);
                            if (diff > sharpest) continue;
                        }
                        if (oriented_ && tolled_ends_) {
                            const Point sp = point(here_cell);
                            if (length_of(sp, end_from_) >= static_cast<double>(setup_.pitch)) {
                                const std::size_t h = static_cast<std::size_t>(heading);
                                if (static_cast<Nm>(step_x[h]) * (sp.x - end_from_.x) + static_cast<Nm>(step_y[h]) * (sp.y - end_from_.y) < 0) continue;
                            }
                        }
                    }
                }
                const std::int64_t nc = here_cell.column + step_x[static_cast<std::size_t>(heading)];
                const std::int64_t nr = here_cell.row + step_y[static_cast<std::size_t>(heading)];
                if (!in_bounds(nc, nr)) continue;
                const Cell cell{nc, nr, here_cell.layer};
                const std::uint32_t nxy = xy_of(nc, nr);
                const std::uint32_t ns = slot_of(here_cell.layer, nxy);
                const bool is_goal = arena.gate_gen[ns] == gate_s && (arena.gate_val[ns] & gate_goal) != 0;
                if ((oriented_ || !is_goal) && has_lanes && barred(cell)) continue;
                if ((!is_goal || !setup_.sense.empty()) && !open_spine(ns, cell)) continue;
                if (bound_ && parts_spine(here.slot, here_cell, ns, cell)) continue;
                int side = static_cast<int>(here.side);
                if (oriented_) {
                    if (side == 0) side = facing(heading, near_axis_);
                    if (side == 0 || !pair_clear_spine(ns, cell, heading, side)) continue;
                    if (here_drilled && !clear_of_drills_spine(cell, heading, side, here)) continue;
                    if (here_heading == undirected && !pair_clear_spine(here.slot, here_cell, heading, side)) continue;
                    if (bend > 0 && !corner_clear_spine(here.slot, here_cell, here_heading, heading, side)) continue;
                }
                const std::int64_t step_len = heading % 2 == 0 ? straight : diagonal;
                const std::int64_t cost = here.cost + step_len + bend * turn_ + crossing_spine(here.slot, ns) + stray_spine(cell, step_len) + hist_step(cell, step_len) +
                                          xtalk_spine(ns, cell, heading, step_len);
                const std::uint64_t skey = pack_key(ns, side, turned_at(cell, heading));
                const std::uint32_t existing = lookup(skey);
                if (existing != none_node) {
                    SpineNode& dst = arena.nodes[existing];
                    if ((dst.flags & flag_closed) != 0 || dst.cost <= cost) continue;
                    dst.cost = cost;
                    dst.written = serial;
                    dst.parent = next.node;
                    dst.heading = static_cast<std::uint8_t>(heading);
                    dst.side = static_cast<std::int8_t>(side);
                    dst.hub_slot = 0;
                    dst.straight_steps = heading == here_heading ? here.straight_steps + 1 : 1;
                    dst.since_via = here_drilled ? here.since_via + step_len : 0;
                    dst.first_drill = here.first_drill;
                    dst.second_drill = here.second_drill;
                    dst.flags = here_drilled ? flag_drilled : 0;
                    heap_push({spine_f(cost, cell, side), serial++, existing, 0, 0});
                } else {
                    SpineNode fresh;
                    fresh.key = skey;
                    fresh.cost = cost;
                    fresh.written = serial;
                    fresh.parent = next.node;
                    fresh.slot = ns;
                    fresh.heading = static_cast<std::uint8_t>(heading);
                    fresh.side = static_cast<std::int8_t>(side);
                    fresh.straight_steps = heading == here_heading ? here.straight_steps + 1 : 1;
                    fresh.since_via = here_drilled ? here.since_via + step_len : 0;
                    fresh.first_drill = here.first_drill;
                    fresh.second_drill = here.second_drill;
                    fresh.flags = here_drilled ? flag_drilled : 0;
                    const std::uint32_t id = insert_node(skey, fresh);
                    heap_push({spine_f(cost, cell, side), serial++, id, 0, 0});
                }
            }
            if (spine_via_ == 0 || here_start || here_heading == undirected || here_cell.layer < low || here_cell.layer > high) continue;
            const std::int64_t run_steps = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
            const std::size_t way = static_cast<std::size_t>(here_heading);
            const std::int64_t hc = here_cell.column + run_steps * step_x[way];
            const std::int64_t hr = here_cell.row + run_steps * step_y[way];
            if (!in_bounds(hc, hr)) continue;
            bool other_has_goal = false;
            bool other_has_nongoal = false;
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer != here_cell.layer && layer_to_slot[layer] >= 0) {
                    if (goal_has_layer[layer] != 0) other_has_goal = true;
                    else other_has_nongoal = true;
                }
            }
            if (!other_has_goal && !other_has_nongoal) continue;
            const std::uint32_t hub_xy = xy_of(hc, hr);
            const std::uint32_t hub_slot = slot_of(here_cell.layer, hub_xy);
            const std::uint16_t pbit = pending_bit(here_heading, here.side);
            if (arena.pending_gen[hub_slot] == pending_s && (arena.pending_mask[hub_slot] & pbit) != 0) continue;
            if (arena.drill_gen[hub_xy] == drill_s && (arena.drill_val[hub_xy] & val_free) == 0) continue;
            const std::int64_t hop_penalty = (here_drilled && here.since_via < min_hop_cost_) ? via_ : 0;
            const std::int64_t leg_in = run_steps * (here_heading % 2 == 0 ? straight : diagonal);
            bool any_delta = false;
            std::int64_t min_f = 0;
            std::int64_t min_prune = 0;
            for (const ViaTurn vt : via_turns) {
                if ((vt.delta != 0 || vt.flip) && !oriented_) continue;
                const int out = (here_heading + vt.delta + directions) % directions;
                const std::size_t leave = static_cast<std::size_t>(out);
                const std::int64_t lc = hc + run_steps * step_x[leave];
                const std::int64_t lr = hr + run_steps * step_y[leave];
                if (!in_bounds(lc, lr)) continue;
                const int out_side = vt.flip ? -static_cast<int>(here.side) : static_cast<int>(here.side);
                const int turn_steps = std::abs(vt.delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
                const std::int64_t leg_out = run_steps * (out % 2 == 0 ? straight : diagonal);
                const Point land_pt{board_.outline.x0 + lc * setup_.pitch, board_.outline.y0 + lr * setup_.pitch};
                std::int64_t min_extra = std::numeric_limits<std::int64_t>::max();
                if (other_has_goal) {
                    const std::int64_t goal_extra =
                        (length_of(land_pt, end_to_) > static_cast<double>(spine_run_ + setup_.pitch * 2) && wrong_polarity(land_pt, out_side))
                            ? std::min(via_, flip_turn_cost)
                            : std::int64_t{0};
                    min_extra = std::min(min_extra, goal_extra);
                }
                if (other_has_nongoal) {
                    min_extra = std::min(min_extra, wrong_polarity(land_pt, out_side) ? flip_turn_cost : std::int64_t{0});
                }
                const std::int64_t planar_lb = here.cost + via_ + hop_penalty + leg_in + leg_out + turn_steps * turn_ +
                                               greed_ * estimate_planar(lc, lr) / greed_base;
                const std::int64_t f_lb = planar_lb + min_extra;
                if (!any_delta || f_lb < min_f) min_f = f_lb;
                if (!any_delta || planar_lb < min_prune) min_prune = planar_lb;
                any_delta = true;
            }
            if (!any_delta || (best && min_prune >= best_cost)) continue;
            arena.pending.push_back({next.node, hub_xy, hub_slot, serial});
            heap_push({min_f, serial++, 0, 0, arena.pending.size()});
        }
        return best;
    }

    void set_window(const Box& window) {
        window_ = window;
        legal_.clear();
        drill_.clear();
        visits_.clear();
        soft_.clear();
        soft_drill_.clear();
        paired_.clear();
        drilled_.clear();
        cornered_.clear();
        under_.clear();
        xtalk_.clear();
        noted_.clear();
        deferred_via_blockers_.clear();
        deferred_pour_sites_.clear();
    }

    SearchResult result(std::optional<Path> path) const {
        std::vector<std::size_t> pour_ids;
        std::unordered_set<std::size_t> pour_seen;
        if (setup_.need_blockers && (!path || (setup_.collect_pour_blockers_on_soft && !crossed_.empty()))) {
            for (const Item& p : deferred_pour_sites_) {
                for (const std::size_t id : world_.pour_pierce_blockers(p, setup_.soft_from, setup_.firm)) {
                    if (pour_seen.insert(id).second) pour_ids.push_back(id);
                }
            }
        }
        if (!path && setup_.need_blockers) {
            for (const DeferredViaBlocker& d : deferred_via_blockers_) {
                if (std::all_of(d.ids.begin(), d.ids.end(), [&](std::size_t id) { return blockers_.count(id) != 0; })) continue;
                const bool ok = d.gang ? gang_pierces_safely_cached(d.hub, gang_vias_at(d.hub, d.alt), d.alt)
                                       : pierces_safely_cached(d.probe);
                if (ok) {
                    for (const std::size_t id : d.ids) blockers_.insert(id);
                }
            }
        }
        SearchResult out;
        out.path = std::move(path);
        out.pour_blockers = pour_ids;
        if (setup_.need_blockers && (!out.path || (setup_.collect_pour_blockers_on_soft && !crossed_.empty())))
            out.pour_probes = deferred_pour_sites_;
        const bool merge_pour = !out.path && setup_.need_blockers;
        const std::size_t pour_count = merge_pour ? pour_ids.size() : 0;
        if (merge_pour) out.blockers = std::move(pour_ids);
        out.blockers.reserve(pour_count + blockers_.size());
        for (const std::size_t id : blockers_) {
            if (merge_pour && pour_seen.count(id) != 0) continue;
            out.blockers.push_back(id);
        }
        std::sort(out.blockers.begin() + static_cast<std::ptrdiff_t>(pour_count), out.blockers.end());
        out.crossed = crossed_;
        out.opened = opened_;
        out.exhausted = exhausted_;
        return out;
    }

    bool exhausted() const { return exhausted_; }

    Nm width() const { return 2 * half_; }
    const Box& outline() const { return board_.outline; }

private:
    const World& world_;
    const SearchSetup& setup_;
    int net_;
    const Board& board_;
    const std::vector<std::uint32_t>* way_ = nullptr;
    Nm half_ = 0, sag_ = 0, spine_half_ = 0, spine_via_ = 0, spine_drill_ = 0, spine_run_ = 0, gang_reach_ = 0, gang_drill_ = 0, gang_via_half_ = 0, narrow_reach_ = 0;
    std::vector<Point> gang_, gang_alt_;
    mutable std::vector<Item> gang_vias_scratch_, gang_vias_scratch_alt_;
    std::int64_t least_run_ = 0;
    Nm pair_offset_ = 0, pair_half_ = 0, pair_apart_ = 0, pair_sag_ = 0, pair_keep_ = 0, swing_ = 0;
    std::unordered_map<Key, bool> paired_, drilled_, cornered_;
    int partner_ = no_net;
    bool oriented_ = false, tolled_ends_ = false, flat_ = false;
    int start_heading_ = undirected, end_heading_ = undirected;
    std::unordered_set<Key> gated_starts_, gated_ends_;
    struct StubDir {
        Nm dx = 0, dy = 0;
        bool interior = false;
        bool ambiguous = false;
    };
    std::unordered_map<Key, StubDir> stub_heading_at_;
    Point end_from_, end_to_;
    Point near_axis_, far_axis_;
    struct Neck {
        Box bound;
        Nm half = 0, least = 0;
        std::size_t first = 0, last = 0;
    };
    std::vector<Neck> necks_;
    Nm fab_half_ = 0;
    std::vector<Nm> needs_, halves_;
    std::vector<std::size_t> shunned_;
    Nm clearance_ = 0;
    std::int64_t turn_ = 0, via_ = 0, via_reversal_ = 0, single_via_rev_ = 0, greed_ = 0, cross_ = 0, ride_ = 0, pad_dam_toll_ = 0, min_hop_cost_ = 0, soft_split_cost_ = 0;
    bool plane_carried(int net) const {
        return (net == net_ && net_on_plane_) || (net == partner_ && partner_on_plane_) ||
               (net != net_ && net != partner_ && net != no_net &&
                std::any_of(board_.rules.layers.begin(), board_.rules.layers.end(),
                            [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); }));
    }
    std::unordered_map<PierceKey, bool, PierceHash>& ensure_pierce_cache() const {
        return ensure_flat_pierce_cache(world_, net_on_plane_ ? net_ : no_net);
    }
    bool pierces_safely_cached(const Item& probe) const {
        return world_pierces_safely_cached(world_, probe, net_on_plane_ ? net_ : no_net, plane_carried(probe.net) ? probe.net : no_net);
    }
    bool gang_pierces_safely_cached(Point hub, const std::vector<Item>& vias, bool alt = false) const {
        if (vias.empty()) return true;
        if (vias.size() == 1) return pierces_safely_cached(vias.front());
        auto& cache = ensure_pierce_cache();
        const Item& sample = vias.front();
        const PierceKey key{sample.first, sample.last, vias.size(), sample.shape.radius, sample.drill, hub.x, hub.y,
                            plane_carried(sample.net) ? sample.net : no_net, static_cast<std::uint8_t>(alt ? 1 : 0)};
        const auto found = cache.find(key);
        if (found != cache.end()) return found->second;
        const bool ok = world_.pours_admit_group(vias);
        if (cache.size() < static_cast<std::size_t>(pierce_cache_cap.value)) cache.emplace(key, ok);
        return ok;
    }
    bool pair_pierces_safely_cached(const Item& first_via, const Item& second_via) const {
        FlatSpineArena& arena = spine_arena;
        const PlaneGrid* plane0 = board_.rules.layers.empty() ? nullptr : world_.plane(0);
        const int effective_net = net_on_plane_ ? net_ : no_net;
        const int effective_partner = partner_on_plane_ ? partner_ : no_net;
        if (arena.pair_pierce_world != &world_ || arena.pair_pierce_board != &board_ || arena.pair_pierce_plane != plane0 ||
            arena.pair_pierce_hole_changes != world_.hole_changes() ||
            arena.pair_pierce_net != effective_net || arena.pair_pierce_partner != effective_partner) {
            arena.pair_pierce_cache.clear();
            arena.pair_pierce_world = &world_;
            arena.pair_pierce_board = &board_;
            arena.pair_pierce_plane = plane0;
            arena.pair_pierce_hole_changes = world_.hole_changes();
            arena.pair_pierce_net = effective_net;
            arena.pair_pierce_partner = effective_partner;
        }
        const auto sig_of = [&](const Item& v) {
            return ViaSig{v.shape.core[0].x, v.shape.core[0].y, v.shape.radius, v.drill, v.first, v.last, plane_carried(v.net) ? v.net : no_net};
        };
        ViaSig a = sig_of(first_via);
        ViaSig b = sig_of(second_via);
        if (b < a) std::swap(a, b);
        const PairPierceKey key{a, b};
        const auto found = arena.pair_pierce_cache.find(key);
        if (found != arena.pair_pierce_cache.end()) return found->second;
        const bool ok = world_.pours_admit_group({first_via, second_via});
        if (arena.pair_pierce_cache.size() < static_cast<std::size_t>(pair_pierce_cache_cap.value))
            arena.pair_pierce_cache.emplace(key, ok);
        return ok;
    }
    bool net_on_plane_ = false, partner_on_plane_ = false;
    Box window_;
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
    struct DeferredViaBlocker {
        Point hub{};
        Item probe{};
        bool gang = false;
        bool alt = false;
        std::vector<std::size_t> ids;
    };
    mutable std::vector<DeferredViaBlocker> deferred_via_blockers_;
    mutable std::vector<Item> deferred_pour_sites_;
    std::size_t opened_ = 0;
    bool exhausted_ = false;
};

Box grown_within(Box box, Nm by, const Box& limit) {
    return {std::max(limit.x0, box.x0 - by), std::max(limit.y0, box.y0 - by), std::min(limit.x1, box.x1 + by), std::min(limit.y1, box.y1 + by)};
}

bool covers(const Box& a, const Box& b) { return a.x0 <= b.x0 && a.y0 <= b.y0 && a.x1 >= b.x1 && a.y1 >= b.y1; }

SearchResult search(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals,
                    bool guarded, const std::pair<Point, std::size_t>* spot = nullptr) {
    Search engine(world, setup, net, guarded);
    if (spot) engine.stay_flat();
    std::vector<Cell> starts, ends;
    Box span = world.item(sources.front()).shape.bound();
    for (const std::size_t id : sources)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    for (const std::size_t id : goals)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    engine.index_stubs(sources);
    for (const std::size_t id : sources) {
        const std::vector<Cell> cells = engine.cells_on(world.item(id));
        starts.insert(starts.end(), cells.begin(), cells.end());
        span = layout::united(span, world.item(id).shape.bound());
    }
    std::vector<Cell> goal_cells;
    std::unordered_set<Key> wanted;
    std::vector<Box> targets;
    for (const std::size_t id : goals) {
        for (const Cell& cell : engine.cells_on(world.item(id))) {
            wanted.insert(cell_key(cell));
            goal_cells.push_back(cell);
        }
        targets.push_back(world.item(id).shape.bound());
        span = layout::united(span, world.item(id).shape.bound());
    }
    if (spot) {
        targets.push_back({spot->first.x, spot->first.y, spot->first.x, spot->first.y});
        span = layout::united(span, targets.back());
    }
    if (starts.empty() || (!spot && wanted.empty())) return engine.result(std::nullopt);
    const bool ignore_guide = setup.off_plane && std::any_of(world.board().rules.layers.begin(), world.board().rules.layers.end(),
                                                             [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
    if (setup.guide != nullptr && !ignore_guide)
        if (const std::optional<Box> way = setup.guide->extent_of(net)) span = layout::united(span, *way);
    const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
    std::vector<double> field;
    if (setup.guide != nullptr && !ignore_guide)
        if (const std::vector<std::uint32_t>* way = setup.guide->way_of(net)) {
            const Board& board = world.board();
            std::vector<char> usable;
            for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
                if (layer < setup.guide->slot_of.size() && setup.guide->slot_of[layer] >= 0) usable.push_back(board.routable(net, layer) ? 1 : 0);
            std::vector<std::uint32_t> ends;
            for (const std::size_t id : goals) {
                const Item& item = world.item(id);
                const Box bound = item.shape.bound();
                for (std::size_t layer = item.first; layer <= item.last; ++layer)
                    if (const std::optional<std::uint32_t> node = setup.guide->node_of({(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2}, layer)) ends.push_back(*node);
            }
            if (spot)
                if (const std::optional<std::uint32_t> node = setup.guide->node_of(spot->first, spot->second)) ends.push_back(*node);
            if (!ends.empty()) field = setup.guide->to_go(*way, ends, usable, static_cast<double>(setup.via) / static_cast<double>(setup.guide->cell));
        }
    std::unordered_map<Key, std::int64_t> nearest;
    const auto estimate = [&](const Cell& cell) -> std::int64_t {
        const Point at = engine.point(cell);
        const auto [known, fresh] = nearest.try_emplace(cell_key({cell.column, cell.row, 0}), -1);
        if (fresh)
            for (const Box& target : targets) {
                const std::int64_t dx = std::max<Nm>({target.x0 - at.x, at.x - target.x1, 0}) / setup.pitch;
                const std::int64_t dy = std::max<Nm>({target.y0 - at.y, at.y - target.y1, 0}) / setup.pitch;
                const std::int64_t value = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
                if (known->second < 0 || value < known->second) known->second = value;
            }
        std::int64_t best = known->second;
        if (!field.empty())
            if (const std::optional<std::uint32_t> node = setup.guide->node_of(at, cell.layer)) {
                const double coarse = field[*node] - 2;
                if (coarse > 0 && std::isfinite(coarse)) best = std::max(best, static_cast<std::int64_t>(coarse * static_cast<double>(setup.guide->cell) / static_cast<double>(setup.pitch)) * straight);
            }
        return best;
    };
    const bool try_corridor = setup.guide != nullptr && setup.guide->way_of(net) != nullptr && !setup.guide->way_of(net)->empty() && !setup.off_plane && setup.soft_from == 0 && !spot;
    if (try_corridor) {
        const Box window = grown_within(span, setup.margin, engine.outline());
        engine.set_window(window);
        const std::size_t corr_budget = std::max<std::size_t>(1, setup.budget / static_cast<std::size_t>(constants::corridor_share.value));
        if (auto found = engine.run_flat(starts, goal_cells, targets, field, true, corr_budget)) return engine.result(std::move(found));
    }
    Nm margin = setup.margin;
    std::size_t rounds = 0;
    for (;;) {
        ++rounds;
        const Box window = grown_within(span, margin, engine.outline());
        engine.set_window(window);
        if (spot) {
            wanted.clear();
            goal_cells.clear();
            const Box& outline = engine.outline();
            const Nm reach = engine.width() / 2;
            for (Nm x = spot->first.x - reach; x <= spot->first.x + reach + setup.pitch; x += setup.pitch)
                for (Nm y = spot->first.y - reach; y <= spot->first.y + reach + setup.pitch; y += setup.pitch) {
                    const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, spot->second};
                    if (length_of(engine.point(cell), spot->first) <= static_cast<double>(reach) && engine.open_cell(cell)) {
                        wanted.insert(cell_key(cell));
                        goal_cells.push_back(cell);
                    }
                }
            if (wanted.empty()) return engine.result(std::nullopt);
        }
        std::int64_t mc = 0, xc = 0, mr = 0, xr = 0;
        std::vector<std::int32_t> l2s;
        std::vector<std::size_t> s2l;
        if (engine.can_run_flat(starts, goal_cells, mc, xc, mr, xr, l2s, s2l)) {
            if (auto found = engine.run_flat(starts, goal_cells, targets, field, false, setup.budget)) return engine.result(std::move(found));
        } else {
            if (auto found = engine.run(starts, goal, estimate)) return engine.result(std::move(found));
        }
        if (engine.exhausted() || covers(window, engine.outline())) return engine.result(std::nullopt);
        if (setup.margin_rounds > 0 && rounds >= setup.margin_rounds) return engine.result(std::nullopt);
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

bool sound_path(const World& world, const SearchSetup& setup, const Path& path) {
    return std::none_of(path.items.begin(), path.items.end(), [&](const Item& item) {
        if (world.conflict(item)) return true;
        for (const std::size_t id : setup.shun) {
            if (!world.present(id)) continue;
            const Item& other = world.item(id);
            if (other.first <= item.last && item.first <= other.last && touching(item.shape, other.shape)) return true;
        }
        return false;
    });
}

Nm effective_track_width(const World& world, const SearchSetup& setup, int net) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    Nm width = std::max({entry.track, net_entry.min_track, setup.min_track, fab_track_floor(board, entry)});
    if (setup.amps > 0 && setup.sense.empty()) {
        Nm least = 0;
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
            if (!board.routable(net, layer)) continue;
            if (setup.surface && layer != 0 && layer + 1 != board.rules.layers.size()) continue;
            const Nm needed = std::max(width, width_for(setup.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size()));
            least = least == 0 ? needed : std::min(least, needed);
        }
        if (least > width) width = least;
    }
    return width;
}

std::uint64_t board_flat_slots(const World& world, int net, Nm pitch, bool single_layer = false) {
    const Board& board = world.board();
    std::uint64_t routable_layers = 0;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
        if (board.routable(net, layer)) ++routable_layers;
    if (routable_layers == 0) return 0;
    if (single_layer) routable_layers = 1;
    const std::int64_t min_col = floor_div(0, pitch) - 1;
    const std::int64_t max_col = floor_div(board.outline.x1 - board.outline.x0, pitch) + 1;
    const std::int64_t min_row = floor_div(0, pitch) - 1;
    const std::int64_t max_row = floor_div(board.outline.y1 - board.outline.y0, pitch) + 1;
    if (max_col < min_col || max_row < min_row) return 0;
    const std::uint64_t cols = static_cast<std::uint64_t>(max_col - min_col + 1);
    const std::uint64_t rows = static_cast<std::uint64_t>(max_row - min_row + 1);
    return cols * rows * routable_layers;
}

SearchSetup pitched_setup(const World& world, const SearchSetup& setup, int net) {
    if (!setup.sense.empty() || setup.narrowest) return setup;
    const Nm width = effective_track_width(world, setup, net);
    if (width < static_cast<Nm>(constants::wide_pitch_floor.value)) return setup;
    SearchSetup coarse = setup;
    coarse.pitch = std::max(setup.pitch, std::min<Nm>(width / 2, static_cast<Nm>(constants::wide_pitch_cap.value)));
    return coarse;
}

bool track_crosses_split(const World& world, const Item& item) {
    const Board& board = world.board();
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound) return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = world.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !world.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) return true;
        before = here;
    }
    return false;
}

bool snap_allowed(const World& world, const SearchSetup& setup, const Item& item) {
    if (!within(item.shape, world.board().outline, world.board().rules.edge_clearance)) return false;
    if (world.conflict(item) || track_crosses_split(world, item)) return false;
    for (const std::size_t id : setup.shun) {
        if (!world.present(id)) continue;
        const Item& other = world.item(id);
        if (other.first <= item.last && item.first <= other.last && touching(item.shape, other.shape)) return false;
    }
    return true;
}

void snap_end_to_point(const World& world, const SearchSetup& setup, Path& path, bool at_start, Point target) {
    if (path.items.empty()) return;
    const Item proto = at_start ? path.items.front() : path.items.back();
    if (proto.kind != ItemKind::track || proto.shape.count < 2) return;
    const Point end_pt = at_start ? proto.shape.core[0] : proto.shape.core[1];
    const Point other_pt = at_start ? proto.shape.core[1] : proto.shape.core[0];
    if (end_pt == target || other_pt == target) return;
    const auto cross_vec = [](Nm ax, Nm ay, Nm bx, Nm by) -> __int128 {
        return static_cast<__int128>(ax) * static_cast<__int128>(by) - static_cast<__int128>(ay) * static_cast<__int128>(bx);
    };
    const auto dot_vec = [](Nm ax, Nm ay, Nm bx, Nm by) -> __int128 {
        return static_cast<__int128>(ax) * static_cast<__int128>(bx) + static_cast<__int128>(ay) * static_cast<__int128>(by);
    };
    const auto make_seg = [&](Point a, Point b) {
        Item item = proto;
        item.shape = capsule(a, b, proto.shape.radius);
        return item;
    };
    const auto commit_one = [&](Point anchor, Point next) -> bool {
        const Item replaced = at_start ? make_seg(anchor, other_pt) : make_seg(other_pt, anchor);
        const Item leg = at_start ? make_seg(next, anchor) : make_seg(anchor, next);
        if (anchor != end_pt && !snap_allowed(world, setup, replaced)) return false;
        if (!snap_allowed(world, setup, leg)) return false;
        if (anchor != end_pt) {
            (at_start ? path.items.front() : path.items.back()) = replaced;
            path.length += length_of(other_pt, anchor) - length_of(other_pt, end_pt);
        }
        if (at_start) path.items.insert(path.items.begin(), leg);
        else path.items.push_back(leg);
        path.length += length_of(anchor, next);
        return true;
    };
    const auto commit_two = [&](Point anchor, Point mid, Point next) -> bool {
        const Item replaced = at_start ? make_seg(anchor, other_pt) : make_seg(other_pt, anchor);
        const Item leg1 = at_start ? make_seg(mid, anchor) : make_seg(anchor, mid);
        const Item leg2 = at_start ? make_seg(next, mid) : make_seg(mid, next);
        if (anchor != end_pt && !snap_allowed(world, setup, replaced)) return false;
        if (!snap_allowed(world, setup, leg1) || !snap_allowed(world, setup, leg2)) return false;
        if (anchor != end_pt) {
            (at_start ? path.items.front() : path.items.back()) = replaced;
            path.length += length_of(other_pt, anchor) - length_of(other_pt, end_pt);
        }
        if (at_start) {
            const std::array<Item, 2> added{leg2, leg1};
            path.items.insert(path.items.begin(), added.begin(), added.end());
        } else {
            path.items.push_back(leg1);
            path.items.push_back(leg2);
        }
        path.length += length_of(anchor, mid) + length_of(mid, next);
        return true;
    };
    const Nm vx = end_pt.x - other_pt.x, vy = end_pt.y - other_pt.y;
    const __int128 cross = cross_vec(vx, vy, target.x - end_pt.x, target.y - end_pt.y);
    const __int128 dot_from_other = dot_vec(vx, vy, target.x - other_pt.x, target.y - other_pt.y);
    const __int128 dot_from_end = dot_vec(vx, vy, target.x - end_pt.x, target.y - end_pt.y);
    if (cross == 0 && dot_from_other > 0) {
        const Item extended = at_start ? make_seg(target, other_pt) : make_seg(other_pt, target);
        if (snap_allowed(world, setup, extended)) {
            path.length += length_of(other_pt, target) - length_of(other_pt, end_pt);
            (at_start ? path.items.front() : path.items.back()) = extended;
            return;
        }
    }
    const double min_gap = constants::min_split_gap.value;
    if (length_of(end_pt, target) < min_gap) {
        const auto angle_ok = [&](Point next_pt) -> bool {
            const Nm wx = next_pt.x - other_pt.x, wy = next_pt.y - other_pt.y;
            if (dot_vec(vx, vy, wx, wy) < 0) return false;
            if (path.items.size() >= 2) {
                const Item& adj = at_start ? path.items[1] : path.items[path.items.size() - 2];
                if (adj.kind == ItemKind::track && adj.first == proto.first && adj.shape.count >= 2) {
                    const Point adj_near = at_start ? adj.shape.core[0] : adj.shape.core[1];
                    const Point adj_far = at_start ? adj.shape.core[1] : adj.shape.core[0];
                    if (adj_near == other_pt && dot_vec(other_pt.x - adj_far.x, other_pt.y - adj_far.y, wx, wy) < 0) return false;
                }
            }
            return true;
        };
        const Nm dx = target.x - other_pt.x, dy = target.y - other_pt.y;
        const Nm adx = std::abs(dx), ady = std::abs(dy);
        if (dx != 0 && dy != 0 && adx != ady) {
            const Nm diag = std::min(adx, ady);
            const Nm sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
            const Point mid_diag{other_pt.x + sx * diag, other_pt.y + sy * diag};
            const Point mid_str = adx > ady ? Point{other_pt.x + sx * (adx - ady), other_pt.y} : Point{other_pt.x, other_pt.y + sy * (ady - adx)};
            for (const Point mid : {mid_diag, mid_str}) {
                if (length_of(other_pt, mid) < min_gap || length_of(mid, target) < min_gap || !angle_ok(mid)) continue;
                const Item seg1 = at_start ? make_seg(mid, other_pt) : make_seg(other_pt, mid);
                const Item seg2 = at_start ? make_seg(target, mid) : make_seg(mid, target);
                if (!snap_allowed(world, setup, seg1) || !snap_allowed(world, setup, seg2)) continue;
                path.length += length_of(other_pt, mid) + length_of(mid, target) - length_of(other_pt, end_pt);
                if (at_start) {
                    path.items.front() = seg1;
                    path.items.insert(path.items.begin(), seg2);
                } else {
                    path.items.back() = seg1;
                    path.items.push_back(seg2);
                }
                return;
            }
        }
        if (angle_ok(target)) {
            const Item direct = at_start ? make_seg(target, other_pt) : make_seg(other_pt, target);
            if (snap_allowed(world, setup, direct)) {
                path.length += length_of(other_pt, target) - length_of(other_pt, end_pt);
                (at_start ? path.items.front() : path.items.back()) = direct;
                return;
            }
        }
    }
    const auto try_octilinear = [&](Point anchor, bool allow_merge) -> bool {
        const Nm dx = target.x - anchor.x, dy = target.y - anchor.y;
        const Nm adx = std::abs(dx), ady = std::abs(dy);
        if (dx == 0 && dy == 0) return false;
        if (dx == 0 || dy == 0 || adx == ady) {
            if (dot_vec(vx, vy, dx, dy) < 0) return false;
            return commit_one(anchor, target);
        }
        const Nm diag = std::min(adx, ady);
        const Nm sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
        const Point mid_diag{anchor.x + sx * diag, anchor.y + sy * diag};
        const Point mid_str = adx > ady ? Point{anchor.x + sx * (adx - ady), anchor.y} : Point{anchor.x, anchor.y + sy * (ady - adx)};
        if (allow_merge) {
            for (const Point mid : {mid_diag, mid_str}) {
                const Nm lx = mid.x - anchor.x, ly = mid.y - anchor.y;
                if (cross_vec(vx, vy, lx, ly) == 0 && dot_vec(vx, vy, lx, ly) > 0 && commit_one(mid, target)) return true;
            }
        }
        for (const Point mid : {mid_diag, mid_str}) {
            const Nm lx = mid.x - anchor.x, ly = mid.y - anchor.y;
            if (dot_vec(vx, vy, lx, ly) >= 0 && commit_two(anchor, mid, target)) return true;
        }
        return false;
    };
    if (cross != 0 && dot_from_end < 0) {
        Point proj = other_pt;
        if (vy == 0) {
            const Nm lo = std::min(other_pt.x, end_pt.x) + 1;
            const Nm hi = std::max(other_pt.x, end_pt.x) - 1;
            if (lo <= hi) proj = {std::clamp(target.x, lo, hi), other_pt.y};
        } else if (vx == 0) {
            const Nm lo = std::min(other_pt.y, end_pt.y) + 1;
            const Nm hi = std::max(other_pt.y, end_pt.y) - 1;
            if (lo <= hi) proj = {other_pt.x, std::clamp(target.y, lo, hi)};
        } else if (std::abs(vx) == std::abs(vy)) {
            const Nm sx = vx > 0 ? 1 : -1;
            const Nm sy = vy > 0 ? 1 : -1;
            const Nm span = std::abs(vx);
            if (span > 1) {
                const Nm along = (sx * (target.x - other_pt.x) + sy * (target.y - other_pt.y)) / 2;
                const Nm clamped = std::clamp<Nm>(along, 1, span - 1);
                proj = {other_pt.x + sx * clamped, other_pt.y + sy * clamped};
            }
        } else {
            const __int128 len2 = dot_vec(vx, vy, vx, vy);
            if (dot_from_other > 0 && dot_from_other < len2) {
                proj = {other_pt.x + static_cast<Nm>(std::llround(static_cast<double>(vx) * static_cast<double>(dot_from_other) / static_cast<double>(len2))),
                        other_pt.y + static_cast<Nm>(std::llround(static_cast<double>(vy) * static_cast<double>(dot_from_other) / static_cast<double>(len2)))};
            }
        }
        if (proj != other_pt && proj != end_pt) {
            if (try_octilinear(proj, false)) return;
            if (length_of(proj, target) <= constants::direct_snap_limit.value && commit_one(proj, target)) return;
        }
    }
    if (try_octilinear(end_pt, true)) return;
    if (length_of(end_pt, target) <= constants::direct_snap_limit.value && dot_from_end >= 0) commit_one(end_pt, target);
}

std::optional<Point> pick_snap_center(const World& world, const SearchSetup& setup, int net, const Item& seg, bool at_start, const std::vector<std::size_t>& set) {
    if (seg.kind != ItemKind::track || seg.shape.count < 2) return std::nullopt;
    const Point end_pt = at_start ? seg.shape.core[0] : seg.shape.core[1];
    const std::size_t layer = seg.first;
    const Board& board = world.board();
    const Nm via_rad = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via].pad / 2;
    const Shape tip = disc(end_pt, seg.shape.radius);
    for (const ItemKind wanted : {ItemKind::via, ItemKind::pad}) {
        std::optional<Point> best;
        double best_dist = 0;
        for (const std::size_t id : set) {
            const Item& other = world.item(id);
            if (other.kind != wanted || other.first > layer || layer > other.last || !touching(tip, other.shape)) continue;
            const Box bound = other.shape.bound();
            const Point c{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
            const double dist = length_of(end_pt, c);
            const double pad_half = std::hypot(static_cast<double>(bound.x1 - bound.x0) / 2.0, static_cast<double>(bound.y1 - bound.y0) / 2.0);
            const double limit = wanted == ItemKind::via
                                     ? static_cast<double>(other.shape.radius + setup.pitch)
                                     : std::max(static_cast<double>(via_rad), pad_half) + static_cast<double>(seg.shape.radius + setup.pitch);
            if (dist > limit) continue;
            if (!best || dist < best_dist) {
                best = c;
                best_dist = dist;
            }
        }
        if (best) return best;
    }
    const double endpoint_snap = constants::track_snap_gap.value;
    std::optional<Point> best_track;
    double best_track_dist = 0;
    for (const std::size_t id : set) {
        if (!world.present(id)) continue;
        const Item& other = world.item(id);
        if (other.kind != ItemKind::track || other.first > layer || layer > other.last || other.shape.count == 0) continue;
        if (other.sense != seg.sense || (seg.sense && other.owner != seg.owner)) continue;
        if (!touching(tip, other.shape)) continue;
        const Point c0 = other.shape.core[0];
        const Point c1 = other.shape.count > 1 ? other.shape.core[1] : c0;
        if (touching(disc(end_pt, 1), capsule(c0, c1, 0))) return std::nullopt;
        const double max_reach = static_cast<double>(other.shape.radius + seg.shape.radius);
        const double d0 = length_of(end_pt, c0);
        const double d1 = length_of(end_pt, c1);
        Point cand = c0;
        double dist = d0;
        if (d0 <= max_reach || d1 <= max_reach) {
            if (d1 < d0) {
                cand = c1;
                dist = d1;
            }
        } else {
            const Nm vx = c1.x - c0.x, vy = c1.y - c0.y;
            const __int128 len2 = static_cast<__int128>(vx) * vx + static_cast<__int128>(vy) * vy;
            if (len2 == 0) continue;
            const __int128 along = static_cast<__int128>(end_pt.x - c0.x) * vx + static_cast<__int128>(end_pt.y - c0.y) * vy;
            if (along <= 0 || along >= len2) continue;
            const Point foot{c0.x + static_cast<Nm>(std::llround(static_cast<double>(vx) * static_cast<double>(along) / static_cast<double>(len2))),
                             c0.y + static_cast<Nm>(std::llround(static_cast<double>(vy) * static_cast<double>(along) / static_cast<double>(len2)))};
            const double df = length_of(end_pt, foot);
            if (df > max_reach) continue;
            const double f0 = length_of(foot, c0);
            const double f1 = length_of(foot, c1);
            if (f0 <= endpoint_snap && f0 <= f1) {
                cand = c0;
                dist = d0;
            } else if (f1 <= endpoint_snap) {
                cand = c1;
                dist = d1;
            } else {
                cand = foot;
                dist = df;
            }
        }
        if (!best_track || dist < best_track_dist) {
            best_track = cand;
            best_track_dist = dist;
        }
    }
    return best_track;
}

void snap_path_end(const World& world, const SearchSetup& setup, int net, Path& path, bool at_start, const std::vector<std::size_t>& set) {
    if (path.items.empty() || set.empty()) return;
    const Item& seg = at_start ? path.items.front() : path.items.back();
    if (const std::optional<Point> target = pick_snap_center(world, setup, net, seg, at_start, set)) snap_end_to_point(world, setup, path, at_start, *target);
}

void widen_necked_path(const World& world, const SearchSetup& setup, int net, Path& path) {
    if (!setup.sense.empty() || path.items.empty()) return;
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm base_track = std::max({entry.track, net_entry.min_track, setup.min_track, fab_track_floor(board, entry)});
    const Nm min_half = (neck_floor_for(board, setup, net, std::numeric_limits<Nm>::max()) + 1) / 2;
    const auto full_half_on = [&](std::size_t layer) -> Nm {
        Nm needs_layer = 0;
        if (setup.amps > 0 && layer < board.rules.layers.size() && board.routable(net, layer))
            needs_layer = width_for(setup.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
        return (std::max(base_track, needs_layer) + 1) / 2;
    };
    bool has_necked = false;
    for (const Item& item : path.items)
        if (item.kind == ItemKind::track && item.shape.count >= 2 && (item.shape.radius < full_half_on(item.first) || item.shape.radius < min_half)) {
            has_necked = true;
            break;
        }
    if (!has_necked) return;
    struct TapTarget {
        Shape shape;
        std::size_t first = 0, last = 0;
        Nm cap_half = 0;
    };
    std::vector<TapTarget> tap_targets;
    if (!board.taps.empty()) {
        std::unordered_set<std::string> targets;
        for (const auto& pair : board.taps) targets.insert(pair.second);
        const Nm floor_track = fab_track_floor(board, entry);
        for (const Item& fixed_item : board.fixed) {
            if (fixed_item.kind != ItemKind::pad || fixed_item.net != net || fixed_item.owner.empty()) continue;
            if (targets.count(fixed_item.owner) == 0) continue;
            const Box tb = fixed_item.shape.bound();
            const Nm least = std::min(tb.x1 - tb.x0, tb.y1 - tb.y0);
            tap_targets.push_back({fixed_item.shape, fixed_item.first, fixed_item.last, (std::max(least, floor_track) + 1) / 2});
        }
    }
    const auto capped_half = [&](std::size_t layer, Point p0, Point p1, Nm orig_half, Nm candidate_half) -> Nm {
        Nm use_half = candidate_half;
        const Shape wide_probe = capsule(p0, p1, candidate_half);
        const Shape orig_probe = capsule(p0, p1, orig_half);
        for (const TapTarget& target : tap_targets) {
            if (target.first > layer || layer > target.last || target.cap_half >= use_half) continue;
            if (touching(wide_probe, target.shape) || touching(orig_probe, target.shape))
                use_half = std::max(orig_half, std::min(use_half, target.cap_half));
        }
        return use_half;
    };
    const Nm step_pitch = std::max<Nm>(1, setup.pitch);
    std::vector<Item> out;
    out.reserve(path.items.size());
    for (const Item& item : path.items) {
        if (item.kind != ItemKind::track || item.shape.count < 2) {
            out.push_back(item);
            continue;
        }
        const Nm full_half = std::max(full_half_on(item.first), min_half);
        const Nm cur_rad = item.shape.radius;
        const Point a = item.shape.core[0], b = item.shape.core[1];
        if ((cur_rad >= full_half && cur_rad >= min_half) || a == b) {
            out.push_back(item);
            continue;
        }
        const Nm seg_cap = capped_half(item.first, a, b, cur_rad, full_half);
        if (seg_cap == full_half) {
            Item full_seg = item;
            full_seg.shape = capsule(a, b, full_half);
            if (snap_allowed(world, setup, full_seg)) {
                out.push_back(std::move(full_seg));
                continue;
            }
        }
        const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil(length_of(a, b) / static_cast<double>(step_pitch))));
        std::vector<Point> pts;
        pts.reserve(static_cast<std::size_t>(steps) + 1);
        for (std::int64_t i = 0; i <= steps; ++i) {
            pts.push_back({a.x + static_cast<Nm>(static_cast<__int128>(b.x - a.x) * i / steps),
                           a.y + static_cast<Nm>(static_cast<__int128>(b.y - a.y) * i / steps)});
        }
        const auto step_ok = [&](Point p0, Point p1, Nm rad) -> bool {
            Item probe = item;
            probe.shape = capsule(p0, p1, rad);
            return snap_allowed(world, setup, probe);
        };
        std::vector<Nm> radii(static_cast<std::size_t>(steps), cur_rad);
        bool widened_any = false;
        for (std::size_t s = 0; s < static_cast<std::size_t>(steps); ++s) {
            const Nm step_cap = capped_half(item.first, pts[s], pts[s + 1], cur_rad, full_half);
            if (step_cap <= cur_rad) continue;
            if (step_ok(pts[s], pts[s + 1], step_cap)) {
                radii[s] = step_cap;
                widened_any = true;
                continue;
            }
            if (!step_ok(pts[s], pts[s + 1], cur_rad)) continue;
            Nm lo = cur_rad, hi = step_cap;
            if (cur_rad < min_half && min_half < step_cap && step_ok(pts[s], pts[s + 1], min_half)) lo = min_half;
            while (hi - lo > neck_step) {
                const Nm mid = lo + (hi - lo) / 2;
                if (step_ok(pts[s], pts[s + 1], mid)) lo = mid;
                else hi = mid;
            }
            if (lo > cur_rad) {
                radii[s] = lo;
                widened_any = true;
            }
        }
        if (!widened_any) {
            out.push_back(item);
            continue;
        }
        std::vector<Item> pieces;
        bool all_ok = true;
        for (std::size_t s = 0; s < radii.size();) {
            std::size_t end = s + 1;
            while (end < radii.size() && radii[end] == radii[s]) ++end;
            Item piece = item;
            piece.shape = capsule(pts[s], pts[end], radii[s]);
            if (!snap_allowed(world, setup, piece)) {
                all_ok = false;
                break;
            }
            pieces.push_back(std::move(piece));
            s = end;
        }
        if (all_ok && !pieces.empty()) {
            for (Item& piece : pieces) out.push_back(std::move(piece));
        } else {
            out.push_back(item);
        }
    }
    Nm least = 0;
    for (const Item& piece : out)
        if (piece.kind == ItemKind::track)
            least = least == 0 ? 2 * piece.shape.radius : std::min(least, 2 * piece.shape.radius);
    path.items = std::move(out);
    path.least_width = least;
}

SearchResult checked(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    SearchSetup active = pitched_setup(world, setup, net);
    SearchResult exact = search(world, active, net, sources, goals, false);
    const auto carry_pour_blockers = [&](const SearchResult& from, SearchResult& to) {
        if (to.path && (setup.soft_from == 0 || to.crossed.empty())) return;
        for (const std::size_t id : from.pour_blockers) {
            if (std::find(to.pour_blockers.begin(), to.pour_blockers.end(), id) == to.pour_blockers.end())
                to.pour_blockers.push_back(id);
        }
        for (const Item& probe : from.pour_probes) {
            if (std::none_of(to.pour_probes.begin(), to.pour_probes.end(), [&](const Item& prev) {
                    return prev.shape.core[0] == probe.shape.core[0] && prev.first == probe.first && prev.last == probe.last;
                })) {
                to.pour_probes.push_back(probe);
            }
        }
    };
    if (!exact.path && !exact.exhausted && active.pitch > setup.pitch) {
        active.pitch = setup.pitch;
        SearchResult fine = search(world, active, net, sources, goals, false);
        fine.opened += exact.opened;
        carry_pour_blockers(exact, fine);
        exact = std::move(fine);
    }
    const Nm finest = static_cast<Nm>(constants::spot_pitch.value);
    const Nm min_w = effective_track_width(world, setup, net);
    const Nm wide_floor = static_cast<Nm>(constants::wide_pitch_floor.value);
    const bool wide_power_rail = setup.amps > 0 && setup.sense.empty() && min_w >= wide_floor;
    const bool allow_spot = !wide_power_rail && (setup.narrowest || !setup.sense.empty() || min_w < wide_floor);
    if (allow_spot && !exact.path && !exact.exhausted && active.pitch > finest) {
        SearchSetup fine_setup = active;
        fine_setup.pitch = finest;
        const bool capped = board_flat_slots(world, net, finest) > static_cast<std::uint64_t>(constants::flat_limit.value);
        if (capped) {
            fine_setup.margin = std::min(fine_setup.margin, static_cast<Nm>(constants::search_margin.value));
            fine_setup.budget = std::min(fine_setup.budget, static_cast<std::size_t>(constants::probe_budget.value));
            fine_setup.margin_rounds = 1;
        }
        SearchResult fine = search(world, fine_setup, net, sources, goals, false);
        fine.opened += exact.opened;
        if (capped && !fine.path) fine.exhausted = false;
        carry_pour_blockers(exact, fine);
        exact = std::move(fine);
        if (exact.path) active = fine_setup;
    }
    if (!exact.path || (setup.soft_from != 0 && !exact.crossed.empty())) return exact;
    const bool sound = sound_path(world, active, *exact.path);
    if (sound) return exact;
    SearchResult guarded = search(world, active, net, sources, goals, true);
    guarded.opened += exact.opened;
    carry_pour_blockers(exact, guarded);
    return guarded;
}

}

SearchResult find_path_to(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, Point goal, std::size_t layer) {
    if (sources.empty()) throw RouteError("route: a path needs a source");
    const std::pair<Point, std::size_t> spot{goal, layer};
    SearchSetup active = setup;
    SearchResult exact = search(world, active, net, sources, {}, false, &spot);
    const Nm fine = static_cast<Nm>(constants::spot_pitch.value);
    if (!exact.path && !exact.exhausted && active.pitch > fine) {
        SearchSetup fine_setup = active;
        fine_setup.pitch = fine;
        fine_setup.margin = std::min(fine_setup.margin, static_cast<Nm>(constants::search_margin.value));
        fine_setup.budget = std::min(fine_setup.budget, static_cast<std::size_t>(constants::probe_budget.value));
        fine_setup.margin_rounds = 1;
        SearchResult retry = search(world, fine_setup, net, sources, {}, false, &spot);
        retry.opened += exact.opened;
        if (!retry.path && fine_setup.budget < active.budget) retry.exhausted = false;
        if (!retry.path || (setup.soft_from != 0 && !retry.crossed.empty())) {
            for (const std::size_t id : exact.pour_blockers) {
                if (std::find(retry.pour_blockers.begin(), retry.pour_blockers.end(), id) == retry.pour_blockers.end())
                    retry.pour_blockers.push_back(id);
            }
            for (const Item& probe : exact.pour_probes) {
                if (std::none_of(retry.pour_probes.begin(), retry.pour_probes.end(), [&](const Item& prev) {
                        return prev.shape.core[0] == probe.shape.core[0] && prev.first == probe.first && prev.last == probe.last;
                    }))
                    retry.pour_probes.push_back(probe);
            }
        }
        exact = std::move(retry);
        if (exact.path) active = fine_setup;
    }
    if (!exact.path) return exact;
    const bool sound = sound_path(world, active, *exact.path);
    if (sound) {
        snap_path_end(world, active, net, *exact.path, true, sources);
        snap_end_to_point(world, active, *exact.path, false, goal);
        widen_necked_path(world, active, net, *exact.path);
        return exact;
    }
    SearchResult guarded = search(world, active, net, sources, {}, true, &spot);
    guarded.opened += exact.opened;
    if (guarded.path) {
        snap_path_end(world, active, net, *guarded.path, true, sources);
        snap_end_to_point(world, active, *guarded.path, false, goal);
        widen_necked_path(world, active, net, *guarded.path);
    }
    return guarded;
}

namespace {

int heading_of(Point from, Point to) {
    const auto sign = [](Nm value) { return value > 0 ? 1 : value < 0 ? -1 : 0; };
    for (int heading = 0; heading < directions; ++heading)
        if (step_x[static_cast<std::size_t>(heading)] == sign(to.x - from.x) && step_y[static_cast<std::size_t>(heading)] == sign(to.y - from.y)) return heading;
    return undirected;
}

}

SearchResult find_spine(const World& world, const SearchSetup& setup, int net, const PairShape& shape, const std::vector<std::size_t>& layers,
                        const std::vector<std::size_t>& far_layers, const PairTips& tips, const PairGate& near_gate, const PairGate& far_gate, Nm reach) {
    const Point from{(tips.near_first.x + tips.near_second.x) / 2, (tips.near_first.y + tips.near_second.y) / 2};
    const Point to{(tips.far_first.x + tips.far_second.x) / 2, (tips.far_first.y + tips.far_second.y) / 2};
    SearchSetup wide = setup;
    const double scaled = static_cast<double>(constants::pair_budget_floor.value) * length_of(from, to) / constants::lane_length.value;
    wide.budget = std::clamp(static_cast<std::size_t>(std::llround(scaled)), static_cast<std::size_t>(constants::pair_budget_floor.value),
                             static_cast<std::size_t>(constants::pair_budget.value));
    if (setup.budget > 0 && setup.budget < static_cast<std::size_t>(constants::search_budget.value))
        wide.budget = std::min(wide.budget, setup.budget);
    Search engine(world, wide, net, true);
    engine.as_spine(shape);
    engine.orient({tips.near_first.x - tips.near_second.x, tips.near_first.y - tips.near_second.y}, {tips.far_first.x - tips.far_second.x, tips.far_first.y - tips.far_second.y});
    engine.toll_ends(from, to);
    const Nm near_reach = std::min(reach * 2 + reach / 2, std::max(reach, static_cast<Nm>(std::llround(length_of(tips.near_first, tips.near_second) / 2)) + reach / 2));
    const Nm far_reach = std::min(reach * 2 + reach / 2, std::max(reach, static_cast<Nm>(std::llround(length_of(tips.far_first, tips.far_second) / 2)) + reach / 2));
    const auto spread = [&](const PairGate& gate, Nm end_reach) {
        return gate.held ? std::max(end_reach, static_cast<Nm>(std::llround(length_of(gate.inner, gate.outer)))) : end_reach;
    };
    const Nm far_spread = spread(far_gate, far_reach);
    engine.swing_within(2 * far_spread);
    const Box span{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    const double spurn_rad = static_cast<double>(std::min(reach, static_cast<Nm>(constants::pair_spurn_radius.value)));
    const auto near = [&](Point centre, Point first_tip, Point second_tip, const std::vector<std::size_t>& on_layers, const PairGate& gate, Nm end_reach, std::unordered_set<Key>& gated) {
        std::vector<Cell> cells;
        const Box& outline = engine.outline();
        const double run = gate.held ? length_of(gate.inner, gate.outer) : 0;
        Box scan{centre.x - end_reach, centre.y - end_reach, centre.x + end_reach, centre.y + end_reach};
        if (gate.held)
            scan = {std::min(gate.first_lane.x0, gate.second_lane.x0), std::min(gate.first_lane.y0, gate.second_lane.y0), std::max(gate.first_lane.x1, gate.second_lane.x1),
                    std::max(gate.first_lane.y1, gate.second_lane.y1)};
        const auto collect = [&](bool require_sight) {
            for (const std::size_t on : on_layers)
                for (Nm x = scan.x0; x <= scan.x1 + setup.pitch; x += setup.pitch)
                    for (Nm y = scan.y0; y <= scan.y1 + setup.pitch; y += setup.pitch) {
                        const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, on};
                        const Point at = engine.point(cell);
                        bool inside = length_of(at, centre) <= static_cast<double>(end_reach), lined = false;
                        if (gate.held) {
                            const double along = (static_cast<double>(at.x - gate.inner.x) * static_cast<double>(gate.outer.x - gate.inner.x) +
                                                  static_cast<double>(at.y - gate.inner.y) * static_cast<double>(gate.outer.y - gate.inner.y)) / run;
                            const auto held_in = [&](Point track) {
                                for (const Box& box : {gate.first_lane, gate.second_lane})
                                    if (track.x >= box.x0 && track.x <= box.x1 && track.y >= box.y0 && track.y <= box.y1) return true;
                                return false;
                            };
                            const double out_x = static_cast<double>(gate.outer.x - gate.inner.x) / run, out_y = static_cast<double>(gate.outer.y - gate.inner.y) / run;
                            const Point aside{static_cast<Nm>(std::llround(-out_y * static_cast<double>(shape.offset))), static_cast<Nm>(std::llround(out_x * static_cast<double>(shape.offset)))};
                            lined = along >= 0 && along <= run && held_in({at.x + aside.x, at.y + aside.y}) && held_in({at.x - aside.x, at.y - aside.y});
                            inside = lined;
                        }
                        const bool spurned = std::any_of(setup.spurned.begin(), setup.spurned.end(), [&](Point spot) { return length_of(at, spot) <= spurn_rad; });
                        if (inside && !spurned && !engine.barred(cell) && engine.open_cell(cell) &&
                            (!require_sight || (engine.in_sight(net, first_tip, at, on) && engine.in_sight(shape.partner, second_tip, at, on)))) {
                            cells.push_back(cell);
                            if (lined) gated.insert(cell_key(cell));
                        }
                    }
        };
        collect(true);
        if (cells.empty()) collect(false);
        return cells;
    };
    Nm margin = setup.margin + std::max(spread(near_gate, near_reach), far_spread);
    for (;;) {
        const Box window = grown_within(span, margin, engine.outline());
        engine.set_window(window);
        std::unordered_set<Key> gated_starts, gated_ends;
        const std::vector<Cell> starts = near(from, tips.near_first, tips.near_second, layers, near_gate, near_reach, gated_starts);
        const std::vector<Cell> ends = near(to, tips.far_first, tips.far_second, far_layers, far_gate, far_reach, gated_ends);
        engine.gate_headings(near_gate.inner != near_gate.outer ? heading_of(near_gate.inner, near_gate.outer) : undirected,
                             far_gate.inner != far_gate.outer ? heading_of(far_gate.outer, far_gate.inner) : undirected,
                             std::move(gated_starts), std::move(gated_ends));
        if (starts.empty() || ends.empty()) {
            SearchResult none = engine.result(std::nullopt);
            none.note = std::string("no clear point within reach and in straight sight of its ") + (starts.empty() ? "first" : "far") + " pads";
            return none;
        }
        std::int64_t mc = 0, xc = 0, mr = 0, xr = 0;
        std::vector<std::int32_t> l2s;
        std::vector<std::size_t> s2l;
        if (engine.can_run_spine_flat(starts, ends, mc, xc, mr, xr, l2s, s2l)) {
            if (auto found = engine.run_spine_flat(starts, ends)) return engine.result(std::move(found));
        } else {
            std::unordered_set<Key> wanted;
            for (const Cell& cell : ends) wanted.insert(cell_key(cell));
            const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
            const auto estimate = [&](const Cell& cell) -> std::int64_t {
                const Point at = engine.point(cell);
                const std::int64_t dx = std::abs(at.x - to.x) / setup.pitch, dy = std::abs(at.y - to.y) / setup.pitch;
                return straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
            };
            if (auto found = engine.run(starts, goal, estimate)) return engine.result(std::move(found));
        }
        if (engine.exhausted() || covers(window, engine.outline())) return engine.result(std::nullopt);
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

SearchResult find_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    if (sources.empty() || goals.empty()) throw RouteError("route: a path needs a source and a goal");
    SearchResult found = checked(world, setup, net, sources, goals);
    if (!found.path) return found;
    if (found.path->items.size() > 1 && setup.sense.empty()) {
        const Board& board = world.board();
        const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const bool bulk_gang = !setup.allow_single_bulk_via && net_entry.bulk &&
                               (setup.amps >= constants::power_redundant_via_amps.value || setup.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
        if (!(bulk_gang || (setup.amps > 0 && vias_for(setup.amps, board.rules.vias[entry.via].drill) > 1))) {
            const auto via_hits = [&](const Item& item, const std::vector<std::size_t>& set) {
                if (item.kind != ItemKind::via) return false;
                const Shape center = disc(item.shape.core[0], 0);
                return std::any_of(set.begin(), set.end(), [&](std::size_t id) {
                    const Item& other = world.item(id);
                    return other.first <= item.last && item.first <= other.last && touching(center, other.shape);
                });
            };
            std::vector<Item>& items = found.path->items;
            std::size_t first_goal = items.size();
            for (std::size_t i = 0; i + 1 < items.size(); ++i)
                if (via_hits(items[i], goals)) {
                    first_goal = i;
                    break;
                }
            if (first_goal + 1 < items.size()) {
                items.resize(first_goal + 1);
                found.path->length = 0;
                found.path->vias = 0;
                found.path->least_width = 0;
                for (const Item& item : items) {
                    if (item.kind == ItemKind::via) ++found.path->vias;
                    else if (item.kind == ItemKind::track) {
                        found.path->length += length_of(item.shape.core[0], item.shape.core[1]);
                        found.path->least_width = found.path->least_width == 0 ? 2 * item.shape.radius : std::min(found.path->least_width, 2 * item.shape.radius);
                    }
                }
            }
        }
    }
    const SearchSetup snap_setup = pitched_setup(world, setup, net);
    snap_path_end(world, snap_setup, net, *found.path, true, sources);
    snap_path_end(world, snap_setup, net, *found.path, false, goals);
    if (setup.soft_from == 0 || found.crossed.empty()) widen_necked_path(world, snap_setup, net, *found.path);
    return found;
}

SearchResult find_plane_drop(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources) {
    if (sources.empty()) throw RouteError("route: a plane drop needs a source");
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Item& pad = world.item(sources.front());
    const Box bound = pad.shape.bound();
    const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    Point seed = centre;
    double farthest_tip = 0;
    for (std::size_t idx = 1; idx < sources.size(); ++idx) {
        const Item& src = world.item(sources[idx]);
        if (src.kind != ItemKind::track) continue;
        for (std::size_t end = 0; end < src.shape.count; ++end) {
            const Point tip = src.shape.core[end];
            const double dist = length_of(tip, centre);
            if (dist > farthest_tip) {
                farthest_tip = dist;
                seed = tip;
            }
        }
    }
    const Nm pitch = setup.pitch, reach = static_cast<Nm>(constants::budget_span.value);
    const Nm column = (seed.x - board.outline.x0 + pitch / 2) / pitch, row = (seed.y - board.outline.y0 + pitch / 2) / pitch;
    SearchResult result;
    std::string refused;
    double refused_at = 0;
    std::size_t tried = 0;
    const auto refuse = [&](Point at, const std::string& why) {
        if (!refused.empty()) return;
        refused = "nearest refused site " + std::to_string(layout::to_mm(at.x)) + "," + std::to_string(layout::to_mm(at.y)) + ": " + why;
        refused_at = length_of(at, centre);
    };
    std::optional<SearchResult> best_soft;
    std::size_t best_soft_nets = 0;
    const auto distinct_nets = [&](const std::vector<std::size_t>& ids) {
        std::set<int> seen;
        for (const std::size_t id : ids)
            if (world.present(id) && world.item(id).net != net) seen.insert(world.item(id).net);
        return seen.size();
    };
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const std::size_t quad_count = static_cast<std::size_t>(constants::drop_quadrants.value);
    const std::size_t quad_cap = static_cast<std::size_t>(constants::drop_quadrant_cap.value);
    const auto quadrant_of = [&](Point at) -> std::size_t {
        const Nm dx = at.x - centre.x, dy = at.y - centre.y;
        if (std::abs(dx) >= std::abs(dy)) return dx >= 0 ? 0 : 1;
        return dy >= 0 ? 2 : quad_count - 1;
    };
    std::unordered_set<SiteKey, SiteKeyHash> failed_geom, failed_pour;
    std::vector<std::size_t> pour_blockers;
    std::unordered_set<std::size_t> pour_blocker_seen;
    std::vector<Point> pour_blocker_pts;
    std::vector<Item> pour_probes;
    std::size_t pour_blocker_sites = 0;
    const std::size_t pour_site_cap = static_cast<std::size_t>(pour_blocker_site_cap.value);
    const auto attach_soft_probes = [&](SearchResult& sr) {
        if (!setup.collect_pour_blockers_on_soft || sr.crossed.empty()) return;
        for (const Item& p : pour_probes) {
            if (std::none_of(sr.pour_probes.begin(), sr.pour_probes.end(), [&](const Item& prev) {
                    return prev.shape.core[0] == p.shape.core[0] && prev.first == p.first && prev.last == p.last;
                }))
                sr.pour_probes.push_back(p);
        }
    };
    const int effective_net = net_carries_plane(board, net) ? net : no_net;
    const auto consider = [&](Point at, bool require_dam, Nm vip_inset, bool force_narrow, bool defer_capped, std::size_t site_limit,
                              std::vector<std::size_t>& quad_fails, std::vector<Point>& deferred) -> std::optional<SearchResult> {
        const SiteKey sk{at.x, at.y};
        if (failed_geom.count(sk) != 0 || failed_pour.count(sk) != 0) return std::nullopt;
        const Item probe = via(board, net, at);
        if (!within(probe.shape, board.outline, board.rules.edge_clearance)) {
            failed_geom.insert(sk);
            return std::nullopt;
        }
        std::uint32_t holds_mask = 0;
        for (std::size_t layer = probe.first; layer <= probe.last; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::plane &&
                board.rules.layers[layer].holds(net, at, probe.shape.radius + entry.clearance, world.plane(layer)))
                holds_mask |= (std::uint32_t{1} << layer);
        if (holds_mask == 0) {
            failed_geom.insert(sk);
            return std::nullopt;
        }
        if (std::any_of(setup.spurned.begin(), setup.spurned.end(), [&](Point spot) { return !apart(probe.shape, disc(spot, probe.shape.radius), 2 * entry.clearance); })) {
            failed_geom.insert(sk);
            return std::nullopt;
        }
        if (require_dam && !world.has_pad_mask_dam(probe, mask_dam, vip_inset)) return std::nullopt;
        bool on_main = false;
        for (std::size_t layer = probe.first; layer <= probe.last && !on_main; ++layer)
            if ((holds_mask & (std::uint32_t{1} << layer)) != 0 && world.lands_on_main_plane(layer, probe)) on_main = true;
        if (!on_main) {
            failed_geom.insert(sk);
            return std::nullopt;
        }
        const auto has_same_drill = [&]() {
            bool hit = false;
            world.each_meeting(probe, [&](std::size_t id) {
                if (world.item(id).drill > 0 && world.item(id).shape.core[0] == at) {
                    hit = true;
                    return false;
                }
                return true;
            });
            return hit;
        };
        const bool pour_ok = world_pierces_safely_cached(world, probe, effective_net, effective_net);
        if (!pour_ok) {
            failed_pour.insert(sk);
            refuse(at, "the pour guard, as a hole there would leave a pour narrower than its current needs");
            if (setup.soft_from > 0 && pour_blocker_sites < pour_site_cap) {
                bool copper_clear = true;
                world.conflicts_into(probe, flat_arena.scratch, no_net);
                for (const std::size_t id : flat_arena.scratch) {
                    if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id)) {
                        copper_clear = false;
                        break;
                    }
                }
                if (copper_clear && !has_same_drill() &&
                    std::none_of(pour_blocker_pts.begin(), pour_blocker_pts.end(), [&](Point pt) {
                        return length_of(pt, probe.shape.core[0]) < pour_blocker_site_spacing.value;
                    })) {
                    pour_blocker_pts.push_back(probe.shape.core[0]);
                    pour_probes.push_back(probe);
                    ++pour_blocker_sites;
                    for (const std::size_t id : world.pour_pierce_blockers(probe, setup.soft_from, setup.firm)) {
                        if (pour_blocker_seen.insert(id).second) pour_blockers.push_back(id);
                    }
                }
            }
            return std::nullopt;
        }
        std::vector<std::size_t> via_crossed;
        if (setup.soft_from == 0) {
            std::size_t blocker = 0;
            if (world.first_conflict_ignoring(probe, no_net, &blocker)) {
                failed_geom.insert(sk);
                result.blockers.push_back(blocker);
                refuse(at, std::string(kind_name(world.item(blocker).kind)) + " " + world.item(blocker).owner + " of " +
                               (world.item(blocker).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(blocker).net)].name));
                return std::nullopt;
            }
        } else {
            world.conflicts_into(probe, flat_arena.scratch, no_net);
            for (const std::size_t id : flat_arena.scratch) {
                if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id)) {
                    failed_geom.insert(sk);
                    result.blockers.push_back(id);
                    refuse(at, std::string(kind_name(world.item(id).kind)) + " " + world.item(id).owner + " of " +
                                   (world.item(id).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(id).net)].name));
                    return std::nullopt;
                }
                via_crossed.push_back(id);
            }
        }
        if (has_same_drill()) {
            failed_geom.insert(sk);
            return std::nullopt;
        }
        if (std::any_of(sources.begin(), sources.end(), [&](std::size_t id) {
                const Item& source = world.item(id);
                return source.first <= probe.last && probe.first <= source.last && touching(probe.shape, source.shape);
            })) {
            ++tried;
            SearchResult landed = result;
            landed.path = Path{{via(board, net, at)}, 0, 1, 0};
            landed.crossed.insert(landed.crossed.end(), via_crossed.begin(), via_crossed.end());
            if (via_crossed.empty()) return landed;
            const std::size_t count = distinct_nets(landed.crossed);
            if (count <= 1) {
                attach_soft_probes(landed);
                return landed;
            }
            if (!best_soft || count < best_soft_nets) {
                best_soft = std::move(landed);
                best_soft_nets = count;
            }
            return std::nullopt;
        }
        const std::size_t q = quadrant_of(at);
        if (defer_capped && quad_fails[q] >= quad_cap) {
            if (deferred.size() < site_limit) deferred.push_back(at);
            return std::nullopt;
        }
        ++tried;
        SearchSetup aimed = setup;
        if (force_narrow) aimed.narrowest = true;
        const double away = length_of(at, centre);
        aimed.budget = std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(setup.budget) * away / constants::budget_span.value));
        SearchResult found = find_path_to(world, aimed, net, sources, at, pad.first);
        result.opened += found.opened;
        result.exhausted = result.exhausted || found.exhausted;
        result.blockers.insert(result.blockers.end(), found.blockers.begin(), found.blockers.end());
        result.crossed.insert(result.crossed.end(), found.crossed.begin(), found.crossed.end());
        if (!found.path) {
            if (setup.soft_from > 0) {
                for (const Item& p : found.pour_probes) {
                    if (pour_probes.size() >= pour_site_cap) break;
                    if (std::none_of(pour_probes.begin(), pour_probes.end(), [&](const Item& prev) {
                            return prev.shape.core[0] == p.shape.core[0] && prev.first == p.first && prev.last == p.last;
                        }))
                        pour_probes.push_back(p);
                }
            }
            ++quad_fails[q];
            return std::nullopt;
        }
        snap_end_to_point(world, aimed, *found.path, false, at);
        const Nm vip_std = static_cast<Nm>(constants::vip_edge_inset.value);
        if (vip_inset > vip_std && found.path->length > constants::large_pad_vip_detour_cap.value) {
            ++quad_fails[q];
            return std::nullopt;
        }
        found.path->items.push_back(via(board, net, at));
        ++found.path->vias;
        found.opened = result.opened;
        found.crossed.insert(found.crossed.end(), via_crossed.begin(), via_crossed.end());
        if (via_crossed.empty() && found.crossed.empty()) return found;
        const std::size_t count = distinct_nets(found.crossed);
        if (!best_soft || count < best_soft_nets) {
            best_soft = std::move(found);
            best_soft_nets = count;
        }
        ++quad_fails[q];
        return std::nullopt;
    };
    const auto run_pass = [&](bool require_dam, Nm vip_inset, bool force_narrow) -> std::optional<SearchResult> {
        const std::size_t site_limit = require_dam ? static_cast<std::size_t>(constants::drop_sites_max.value) : static_cast<std::size_t>(constants::drop_sites.value);
        tried = 0;
        std::vector<std::size_t> quad_fails(quad_count, 0);
        std::vector<Point> deferred;
        const auto all_quads_capped = [&]() {
            return require_dam && deferred.size() >= site_limit &&
                   std::all_of(quad_fails.begin(), quad_fails.end(), [&](std::size_t count) { return count >= quad_cap; });
        };
        for (Nm ring = 0; ring * pitch <= reach && tried < site_limit && result.opened < setup.budget && !all_quads_capped(); ++ring) {
            const std::vector<std::pair<Nm, Nm>>& offsets = ring_offsets(ring);
            for (const auto& [across, down] : offsets) {
                if (tried >= site_limit || result.opened >= setup.budget || all_quads_capped()) break;
                const Point at{board.outline.x0 + (column + across) * pitch, board.outline.y0 + (row + down) * pitch};
                if (auto found = consider(at, require_dam, vip_inset, force_narrow, require_dam, site_limit, quad_fails, deferred)) return found;
            }
        }
        for (const Point at : deferred) {
            if (tried >= site_limit || result.opened >= setup.budget) break;
            if (auto found = consider(at, require_dam, vip_inset, force_narrow, false, site_limit, quad_fails, deferred)) return found;
        }
        if (best_soft) {
            best_soft->opened = result.opened;
            attach_soft_probes(*best_soft);
            return *best_soft;
        }
        return std::nullopt;
    };
    const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
    const Nm large_span_nm = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm large_inset_nm = static_cast<Nm>(constants::large_pad_vip_inset.value);
    const ViaKind& vk = board.rules.vias[entry.via];
    const Nm via_rad = vk.pad / 2;
    const Box pad_box = pad.shape.bound();
    const bool large_pad = pad.first == pad.last && pad_box.x1 - pad_box.x0 >= large_span_nm && pad_box.y1 - pad_box.y0 >= large_span_nm;
    const Nm ep_min = static_cast<Nm>(ep_vip_min_span.value);
    const Nm ep_sep = std::max({vk.pad + entry.clearance, vk.drill + board.rules.hole_spacing, (vk.drill + vk.pad) / 2 + board.rules.hole_clearance}) + 1;
    std::vector<std::pair<bool, Nm>> tiers;
    if (large_pad && large_inset_nm > vip_inset_nm) tiers.emplace_back(true, large_inset_nm);
    tiers.emplace_back(true, vip_inset_nm);
    tiers.emplace_back(true, 0);
    for (const auto& [require_dam, vip_inset] : tiers) {
        if (board.rules.pad_vias && require_dam && vip_inset > 0 && pad.first == pad.last && board.references.count(net) != 0 &&
            pad_box.x1 - pad_box.x0 >= ep_min && pad_box.y1 - pad_box.y0 >= ep_min) {
            const Nm off_x = (pad_box.x1 - pad_box.x0) / static_cast<Nm>(quad_count);
            const Nm off_y = (pad_box.y1 - pad_box.y0) / static_cast<Nm>(quad_count);
            if (2 * off_x >= ep_sep && 2 * off_y >= ep_sep) {
                const Nm group_rad = off_x + off_y + via_rad;
                const Nm group_drill = 2 * (off_x + off_y) + vk.drill;
                const Item group_probe{ItemKind::via, net, vk.first, vk.last, disc(centre, group_rad), group_drill, {}, 0};
                if (world.pierces_safely(group_probe)) {
                    const std::array grid_pts{
                        Point{centre.x - off_x, centre.y - off_y},
                        Point{centre.x + off_x, centre.y - off_y},
                        Point{centre.x - off_x, centre.y + off_y},
                        Point{centre.x + off_x, centre.y + off_y},
                    };
                    std::vector<Item> array_vias;
                    for (const Point pt : grid_pts) {
                        if (!contains_disc(pad.shape, pt, via_rad + vip_inset)) continue;
                        std::vector<std::size_t> q_fails(quad_count, 0);
                        std::vector<Point> q_def;
                        if (auto hit = consider(pt, require_dam, vip_inset, false, false, 1, q_fails, q_def);
                            hit && hit->path && hit->path->items.size() == 1 && hit->crossed.empty()) {
                            array_vias.push_back(hit->path->items.front());
                        }
                    }
                    if (array_vias.size() >= 2) {
                        SearchResult grouped;
                        grouped.opened = result.opened;
                        grouped.path = Path{std::move(array_vias), 0, 0};
                        grouped.path->vias = grouped.path->items.size();
                        return grouped;
                    }
                }
            }
        }
        if (board.rules.pad_vias && contains_disc(pad.shape, centre, via_rad + vip_inset)) {
            std::vector<std::size_t> direct_fails(quad_count, 0);
            std::vector<Point> direct_deferred;
            if (auto direct = consider(centre, require_dam, vip_inset, false, false, 1, direct_fails, direct_deferred)) return *direct;
        }
        if (auto found = run_pass(require_dam, vip_inset, false)) return *found;
        if (result.opened >= setup.budget) {
            result.exhausted = true;
            break;
        }
        if (require_dam && !result.exhausted && !setup.narrowest) {
            if (auto found = run_pass(true, vip_inset, true)) return *found;
            if (result.opened >= setup.budget) {
                result.exhausted = true;
                break;
            }
        }
    }
    if (!pour_probes.empty()) result.pour_probes = std::move(pour_probes);
    if (!pour_blockers.empty()) {
        result.pour_blockers = pour_blockers;
        std::vector<std::size_t> merged = std::move(pour_blockers);
        std::unordered_set<std::size_t> existing_blockers(merged.begin(), merged.end());
        merged.reserve(merged.size() + result.blockers.size());
        for (const std::size_t id : result.blockers) {
            if (existing_blockers.insert(id).second) merged.push_back(id);
        }
        result.blockers = std::move(merged);
    }
    result.note = tried > 0 ? "no way to any of the " + std::to_string(tried) + " nearest places for a via to its plane"
                            : "no place for a via to its plane within " + std::to_string(layout::to_mm(reach)) + " mm" + (refused.empty() ? "" : ", " + refused + " (" + std::to_string(layout::to_mm(static_cast<Nm>(refused_at))) + " mm away)");
    return result;
}

}
