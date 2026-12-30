#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant pair_span_solo_fail_cap{"pair_span_solo_fail_cap", 2, "failures", "policy",
    "repeated failures of the same differential pair span across rounds before capping later attempts to speculative budget and skipping yield retries"};
constexpr NamedConstant pair_replay_board_cache_cap{"pair_replay_board_cache_cap", 8, "boards", "policy",
    "maximum distinct board signatures retained in the in-memory differential pair replay cache across route_ready retries"};
constexpr NamedConstant global_multilayer_sig_min{"global_multilayer_sig_min", 4, "layers", "policy",
    "minimum signal layer count above which global planning lowers its layer-change via cost multiplier to utilize inner layers"};
constexpr NamedConstant global_multilayer_via_ratio{"global_multilayer_via_ratio", 1.5, "ratio", "policy",
    "via cost multiplier used by the global planner on multilayer boards with at least global_multilayer_sig_min signal layers"};
[[maybe_unused]] constexpr std::array route_run_driver_pairs_apply_registry{
    pair_span_solo_fail_cap, pair_replay_board_cache_cap, global_multilayer_sig_min, global_multilayer_via_ratio};

double global_via_ratio_for(const Board& board) {
    std::size_t sig_layers = 0;
    for (const Layer& layer : board.rules.layers)
        if (layer.kind == LayerKind::signal) ++sig_layers;
    return sig_layers >= static_cast<std::size_t>(global_multilayer_sig_min.value)
               ? global_multilayer_via_ratio.value
               : constants::global_via_ratio.value;
}

struct PairReplayThreadState {
    bool allow_replay = false;
    bool record_cache = false;
    std::size_t hits = 0;
    std::vector<std::string> replayed_nets;
};

thread_local PairReplayThreadState tls_pair_replay;

struct PairReplayBoardKey {
    Box outline{};
    std::size_t layer_count = 0;
    std::size_t net_count = 0;
    std::size_t pair_count = 0;
    Nm edge_clearance = 0;
    Nm hole_clearance = 0;
    Nm hole_spacing = 0;
    Nm least_track = 0;
    bool pad_vias = true;
    std::uint64_t layout_hash = 0;

    bool operator==(const PairReplayBoardKey& o) const {
        return outline.x0 == o.outline.x0 && outline.y0 == o.outline.y0 && outline.x1 == o.outline.x1 &&
               outline.y1 == o.outline.y1 && layer_count == o.layer_count && net_count == o.net_count &&
               pair_count == o.pair_count && edge_clearance == o.edge_clearance &&
               hole_clearance == o.hole_clearance && hole_spacing == o.hole_spacing &&
               least_track == o.least_track && pad_vias == o.pad_vias && layout_hash == o.layout_hash;
    }
};

struct CachedSpanEndKey {
    Point near_first{};
    Point near_second{};
    Point far_first{};
    Point far_second{};
    std::string near_first_owner;
    std::string near_second_owner;
    std::string far_first_owner;
    std::string far_second_owner;

    bool operator==(const CachedSpanEndKey& o) const {
        return near_first == o.near_first && near_second == o.near_second && far_first == o.far_first &&
               far_second == o.far_second && near_first_owner == o.near_first_owner &&
               near_second_owner == o.near_second_owner && far_first_owner == o.far_first_owner &&
               far_second_owner == o.far_second_owner;
    }
};

struct CachedCoupleRuleKey {
    std::string first_name;
    std::string second_name;
    Nm track = 0;
    Nm clearance = 0;
    Nm pair_width = 0;
    Nm pair_gap = 0;
    Nm skew_limit = 0;
    std::vector<CachedSpanEndKey> spans;

    bool operator==(const CachedCoupleRuleKey& o) const {
        return first_name == o.first_name && second_name == o.second_name && track == o.track &&
               clearance == o.clearance && pair_width == o.pair_width && pair_gap == o.pair_gap &&
               skew_limit == o.skew_limit && spans == o.spans;
    }
};

struct CachedPairSpan {
    std::vector<Item> first_items;
    std::vector<Item> second_items;
    std::vector<std::size_t> first_trunk_idx;
    std::vector<std::size_t> second_trunk_idx;
    std::vector<std::array<std::size_t, 2>> run_idx;
    double coupled_length = 0;
    double loose_length = 0;
    double first_length = 0;
    double second_length = 0;
    double min_hop_length = 0;
    std::size_t vias = 0;
    std::size_t bumps = 0;
    double skew_before = 0;
};

struct CachedCoupleEntry {
    CachedCoupleRuleKey key;
    std::vector<CachedPairSpan> spans;
    bool from_initial_replay = false;
};

using PairNameKey = std::pair<std::string, std::string>;

struct PairReplayBoardCache {
    PairReplayBoardKey board_key;
    std::size_t coupled_spans = 0;
    std::map<PairNameKey, CachedCoupleEntry> couples;
};

std::mutex pair_replay_cache_mutex;
std::vector<PairReplayBoardCache> pair_replay_cache_store;

void mix_hash(std::uint64_t& h, std::uint64_t v) {
    h ^= v + splitmix_gamma.value + (h << splitmix_shift_b.value) + (h >> splitmix_shift_c.value);
    h *= splitmix_first.value;
}

void mix_string(std::uint64_t& h, std::string_view sv) {
    mix_hash(h, static_cast<std::uint64_t>(std::hash<std::string_view>{}(sv)));
}

PairReplayBoardKey compute_board_replay_key(const DriverContext& ctx) {
    const Board& b = ctx.board;
    std::uint64_t h = splitmix_gamma.value;
    for (const Layer& layer : b.rules.layers) {
        mix_string(h, layer.name);
        mix_hash(h, static_cast<std::uint64_t>(layer.kind));
        mix_hash(h, static_cast<std::uint64_t>(layer.copper));
        mix_hash(h, static_cast<std::uint64_t>(layer.below));
    }
    for (const auto& [first_net, second_net] : b.pairs) {
        mix_string(h, b.nets[static_cast<std::size_t>(first_net)].name);
        mix_string(h, b.nets[static_cast<std::size_t>(second_net)].name);
    }
    for (const Item& item : b.fixed) {
        if (item.kind != ItemKind::pad || ctx.paired.count(item.net) == 0) continue;
        const Box box = item.shape.bound();
        mix_string(h, item.owner);
        mix_hash(h, static_cast<std::uint64_t>(item.first));
        mix_hash(h, static_cast<std::uint64_t>(item.last));
        mix_hash(h, static_cast<std::uint64_t>(box.x0));
        mix_hash(h, static_cast<std::uint64_t>(box.y0));
        mix_hash(h, static_cast<std::uint64_t>(box.x1));
        mix_hash(h, static_cast<std::uint64_t>(box.y1));
    }
    return {b.outline, b.rules.layers.size(), b.nets.size(), b.pairs.size(), b.rules.edge_clearance,
            b.rules.hole_clearance, b.rules.hole_spacing, b.rules.least_track, b.rules.pad_vias, h};
}

PairNameKey couple_name_key(const DriverContext& ctx, std::size_t couple) {
    return {net_name(ctx, ctx.couples[couple].first), net_name(ctx, ctx.couples[couple].second)};
}

CachedCoupleRuleKey build_couple_rule_key(const DriverContext& ctx, const std::vector<PairSpan>& spans, std::size_t couple) {
    const State& one = ctx.states[ctx.couples[couple].first];
    const State& two = ctx.states[ctx.couples[couple].second];
    const NetClass& nc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(one.job.net)].net_class];
    CachedCoupleRuleKey key;
    key.first_name = net_name(ctx, ctx.couples[couple].first);
    key.second_name = net_name(ctx, ctx.couples[couple].second);
    key.track = nc.track;
    key.clearance = nc.clearance;
    key.pair_width = nc.pair_width;
    key.pair_gap = nc.pair_gap;
    key.skew_limit = ctx.board.skew_of(one.job.net, two.job.net);
    key.spans.reserve(spans.size());
    for (const PairSpan& sp : spans) {
        key.spans.push_back({
            one.job.terminals[sp.near_first].centre,
            two.job.terminals[sp.near_second].centre,
            one.job.terminals[sp.far_first].centre,
            two.job.terminals[sp.far_second].centre,
            ctx.board.fixed[one.job.terminals[sp.near_first].items.front()].owner,
            ctx.board.fixed[two.job.terminals[sp.near_second].items.front()].owner,
            ctx.board.fixed[one.job.terminals[sp.far_first].items.front()].owner,
            ctx.board.fixed[two.job.terminals[sp.far_second].items.front()].owner,
        });
    }
    return key;
}

std::optional<PairReplayBoardCache> lookup_board_replay_cache(const PairReplayBoardKey& key) {
    std::lock_guard<std::mutex> lock(pair_replay_cache_mutex);
    for (const PairReplayBoardCache& entry : pair_replay_cache_store)
        if (entry.board_key == key) return entry;
    return std::nullopt;
}

std::optional<CachedPairSpan> capture_cached_span(const World& world, const PairResult& pr) {
    if (!pr.coupled) return std::nullopt;
    CachedPairSpan out;
    std::unordered_map<std::size_t, std::size_t> f_map, s_map;
    out.first_items.reserve(pr.first_items.size());
    for (const std::size_t id : pr.first_items) {
        if (!world.present(id)) return std::nullopt;
        f_map[id] = out.first_items.size();
        out.first_items.push_back(world.item(id));
    }
    out.second_items.reserve(pr.second_items.size());
    for (const std::size_t id : pr.second_items) {
        if (!world.present(id)) return std::nullopt;
        s_map[id] = out.second_items.size();
        out.second_items.push_back(world.item(id));
    }
    for (const std::size_t id : pr.first_trunk)
        if (const auto it = f_map.find(id); it != f_map.end()) out.first_trunk_idx.push_back(it->second);
    for (const std::size_t id : pr.second_trunk)
        if (const auto it = s_map.find(id); it != s_map.end()) out.second_trunk_idx.push_back(it->second);
    for (const auto& r : pr.runs) {
        const auto fit = f_map.find(r[0]), sit = s_map.find(r[1]);
        if (fit != f_map.end() && sit != s_map.end()) out.run_idx.push_back({fit->second, sit->second});
    }
    out.coupled_length = pr.coupled_length;
    out.loose_length = pr.loose_length;
    out.first_length = pr.first_length;
    out.second_length = pr.second_length;
    out.min_hop_length = pr.min_hop_length;
    out.vias = pr.vias;
    out.bumps = pr.bumps;
    out.skew_before = pr.skew_before;
    return out;
}

void capture_couple_into_map(const DriverContext& ctx, const std::vector<std::vector<PairSpan>>& couple_spans,
                             std::size_t couple, const CoupleMade& entry,
                             std::map<PairNameKey, CachedCoupleEntry>& dest) {
    if (!entry.all_coupled || entry.spans.size() != couple_spans[couple].size()) return;
    CachedCoupleEntry cached;
    cached.key = build_couple_rule_key(ctx, couple_spans[couple], couple);
    cached.spans.reserve(entry.spans.size());
    for (const PairResult& pr : entry.spans) {
        std::optional<CachedPairSpan> sp = capture_cached_span(ctx.world, pr);
        if (!sp) return;
        cached.spans.push_back(std::move(*sp));
    }
    dest[couple_name_key(ctx, couple)] = std::move(cached);
}

void store_board_replay_cache(const DriverContext& ctx, const PairReplayBoardKey& key,
                              const std::vector<std::vector<PairSpan>>& couple_spans,
                              const std::vector<CoupleMade>& made, std::size_t total_coupled) {
    std::map<PairNameKey, CachedCoupleEntry> fresh;
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple)
        capture_couple_into_map(ctx, couple_spans, couple, made[couple], fresh);
    if (fresh.empty()) return;
    std::lock_guard<std::mutex> lock(pair_replay_cache_mutex);
    for (PairReplayBoardCache& existing : pair_replay_cache_store) {
        if (existing.board_key == key) {
            for (auto& [nk, ce] : fresh) existing.couples[nk] = std::move(ce);
            existing.coupled_spans = std::max(existing.coupled_spans, total_coupled);
            return;
        }
    }
    const std::size_t cap = static_cast<std::size_t>(pair_replay_board_cache_cap.value);
    if (pair_replay_cache_store.size() >= cap) pair_replay_cache_store.erase(pair_replay_cache_store.begin());
    pair_replay_cache_store.push_back({key, total_coupled, std::move(fresh)});
}

bool replay_track_crosses_split(const World& world, const Item& item) {
    const Board& board = world.board();
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net ||
        !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    int before = world.ground_under(item.first, from);
    const Box seg_box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    if (before >= 0 && world.plane_box_uniform(item.first, seg_box, before)) return false;
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !world.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0)
            return true;
        before = here;
    }
    return false;
}

bool replay_item_valid(const World& world, const SearchSetup& search, int net1, int net2, const Item& item) {
    const Board& board = world.board();
    if (item.first > item.last || item.last >= board.rules.layers.size()) return false;
    if (!within(item.shape, board.outline, board.rules.edge_clearance)) return false;
    if (item.kind == ItemKind::track) {
        if (!board.routable(item.net, item.first) || replay_track_crosses_split(world, item)) return false;
    } else if (item.kind == ItemKind::via) {
        const Nm vip_inset = search.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
        if (!world.has_pad_mask_dam(item, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset)) return false;
        if (search.strict_dam && !via_vip_inset_ok(world, item)) return false;
        if (!world.via_connects_plane(item) || !world.pierces_safely(item)) return false;
    }
    for (const Lane& lane : search.lanes) {
        if (lane.net == net1 || lane.net == net2) continue;
        if (item.first <= lane.layer && lane.layer <= item.last && touching(item.shape, rectangle(lane.box))) return false;
    }
    return !world.has_conflict(item);
}

std::vector<std::size_t> replay_end_items(const PairBridge& bridge, const State& state, std::size_t terminal, bool is_first) {
    const auto& groups = is_first ? bridge.first_groups : bridge.second_groups;
    const auto& copper = is_first ? bridge.first_copper : bridge.second_copper;
    const auto git = groups.find(terminal);
    if (git == groups.end()) return with_stubs(state, terminal);
    std::vector<std::size_t> items;
    for (const std::size_t member : git->second) {
        items.insert(items.end(), state.job.terminals[member].items.begin(), state.job.terminals[member].items.end());
        items.insert(items.end(), state.stubs[member].begin(), state.stubs[member].end());
    }
    if (const auto cit = copper.find(terminal); cit != copper.end())
        items.insert(items.end(), cit->second.begin(), cit->second.end());
    return items;
}

bool replay_span_connected(const World& world, const PairBridge& bridge, const State& one, const State& two,
                           const PairSpan& span) {
    const auto linked = [&](const State& st, std::size_t a, std::size_t b, bool is_first) {
        const std::vector<std::size_t> src = replay_end_items(bridge, st, a, is_first);
        const std::vector<std::size_t> dst = replay_end_items(bridge, st, b, is_first);
        const std::vector<std::size_t> reach = copper_from(world, st.job.net, src);
        return std::any_of(dst.begin(), dst.end(), [&](std::size_t id) {
            return std::binary_search(reach.begin(), reach.end(), id);
        });
    };
    return linked(one, span.near_first, span.far_first, true) && linked(two, span.near_second, span.far_second, false);
}

bool precheck_cached_couple(const DriverContext& ctx, const CachedCoupleEntry& cached, int net1, int net2,
                            std::vector<CachedPairSpan>& remapped) {
    remapped = cached.spans;
    std::vector<Item> all_vias;
    for (CachedPairSpan& sp : remapped) {
        for (Item& item : sp.first_items) {
            item.net = net1;
            if (!replay_item_valid(ctx.world, ctx.setup.search, net1, net2, item)) return false;
            if (item.kind == ItemKind::via) all_vias.push_back(item);
        }
        for (Item& item : sp.second_items) {
            item.net = net2;
            if (!replay_item_valid(ctx.world, ctx.setup.search, net1, net2, item)) return false;
            if (item.kind == ItemKind::via) all_vias.push_back(item);
        }
    }
    return all_vias.empty() || ctx.world.pours_admit_group(all_vias);
}

bool commit_cached_spans(DriverContext& ctx, const PairBridge& bridge, const std::vector<PairSpan>& spans,
                         const State& one, const State& two, const std::vector<CachedPairSpan>& remapped,
                         CoupleMade& out_made, std::vector<std::size_t>& all_added) {
    out_made = {};
    out_made.spans.resize(remapped.size());
    for (std::size_t slot = 0; slot < remapped.size(); ++slot) {
        const CachedPairSpan& cs = remapped[slot];
        PairResult& pr = out_made.spans[slot];
        for (const Item& item : cs.first_items) {
            if (ctx.world.has_conflict(item)) return false;
            const std::size_t id = ctx.world.add(item);
            pr.first_items.push_back(id);
            all_added.push_back(id);
        }
        for (const Item& item : cs.second_items) {
            if (ctx.world.has_conflict(item)) return false;
            const std::size_t id = ctx.world.add(item);
            pr.second_items.push_back(id);
            all_added.push_back(id);
        }
        for (const std::size_t idx : cs.first_trunk_idx) pr.first_trunk.push_back(pr.first_items[idx]);
        for (const std::size_t idx : cs.second_trunk_idx) pr.second_trunk.push_back(pr.second_items[idx]);
        for (const auto& r : cs.run_idx) pr.runs.push_back({pr.first_items[r[0]], pr.second_items[r[1]]});
        pr.coupled = true;
        pr.coupled_length = cs.coupled_length;
        pr.loose_length = cs.loose_length;
        pr.first_length = cs.first_length;
        pr.second_length = cs.second_length;
        pr.min_hop_length = cs.min_hop_length;
        pr.vias = cs.vias;
        pr.bumps = cs.bumps;
        pr.skew_before = cs.skew_before;
        if (!replay_span_connected(ctx.world, bridge, one, two, spans[slot])) return false;
    }
    out_made.coupled_spans = remapped.size();
    out_made.all_coupled = !remapped.empty();
    return true;
}

bool try_replay_cached_couple(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                              const std::vector<std::vector<PairSpan>>& couple_spans, std::size_t couple,
                              const CachedCoupleEntry& cached, CoupleMade& out_made) {
    const std::vector<PairSpan>& spans = couple_spans[couple];
    if (spans.empty() || cached.spans.size() != spans.size()) return false;
    if (!(build_couple_rule_key(ctx, spans, couple) == cached.key)) return false;
    const State& one = ctx.states[ctx.couples[couple].first];
    const State& two = ctx.states[ctx.couples[couple].second];
    std::vector<CachedPairSpan> remapped;
    if (!precheck_cached_couple(ctx, cached, one.job.net, two.job.net, remapped)) return false;
    const std::size_t saved_held = ctx.keeper_holder->held;
    const std::size_t saved_notes = ctx.keeper_holder->notes.size();
    bool attempted = false;
    CoupleMade candidate;
    const std::vector<std::size_t> laid = ctx.keeper_holder->lay(ctx.world, [&]() -> std::vector<std::size_t> {
        if (attempted) return {};
        attempted = true;
        const std::size_t mark = ctx.world.mark();
        std::vector<std::size_t> added;
        if (!commit_cached_spans(ctx, bridges[couple], spans, one, two, remapped, candidate, added)) {
            ctx.world.rollback(mark);
            return {};
        }
        return added;
    });
    if (laid.empty()) {
        ctx.keeper_holder->held = saved_held;
        ctx.keeper_holder->notes.resize(saved_notes);
        return false;
    }
    out_made = std::move(candidate);
    return true;
}

}

void set_pair_replay_mode(bool allow_replay, bool record_cache) {
    tls_pair_replay.allow_replay = allow_replay;
    tls_pair_replay.record_cache = record_cache;
    tls_pair_replay.hits = 0;
    tls_pair_replay.replayed_nets.clear();
}

std::size_t last_pair_replay_hits() { return tls_pair_replay.hits; }

std::vector<std::string> last_pair_replay_nets() { return tls_pair_replay.replayed_nets; }

struct BestPairSnapshot {
    std::vector<std::size_t> removed_pre;
    std::vector<std::pair<std::size_t, Item>> added_live;
    std::vector<CoupleMade> made;
    std::vector<State> states;
    std::vector<Lane> lanes;
    std::size_t round = 0;
};

static std::size_t coupled_in(const std::vector<CoupleMade>& made) {
    std::size_t total = 0;
    for (const CoupleMade& entry : made) total += entry.coupled_spans;
    return total;
}

struct PairRoundOutcome {
    std::vector<CoupleMade> made;
    std::vector<char> replayed_mask;
    bool aborted_early = false;
    bool promoted_all_zero = false;
};

static std::vector<std::size_t> suffix_span_counts(const std::vector<std::vector<PairSpan>>& couple_spans,
                                                   const std::vector<std::size_t>& order) {
    std::vector<std::size_t> suffix(order.size(), 0);
    std::size_t acc = 0;
    for (std::size_t i = order.size(); i-- > 0;) {
        suffix[i] = acc;
        acc += couple_spans[order[i]].size();
    }
    return suffix;
}

static void update_round_fail_tracking(const CoupleMade& entry, std::size_t couple, bool in_promoted,
                                       std::size_t prior_coupled, std::vector<char>& solo_failed,
                                       std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed,
                                       std::map<std::pair<std::size_t, std::size_t>, std::size_t>& span_fail_count) {
    const std::size_t fail_cap = static_cast<std::size_t>(pair_span_solo_fail_cap.value);
    bool all_spans_solo_failed = !entry.spans.empty();
    for (std::size_t slot = 0; slot < entry.spans.size(); ++slot) {
        if (entry.spans[slot].coupled) {
            all_spans_solo_failed = false;
            continue;
        }
        const std::size_t fails = ++span_fail_count[{couple, slot}];
        if (in_promoted || fails >= fail_cap) solo_span_failed.insert({couple, slot});
        if (solo_span_failed.count({couple, slot}) == 0) all_spans_solo_failed = false;
    }
    if (!entry.spans.empty() && entry.coupled_spans == 0 && ((in_promoted && prior_coupled == 0) || all_spans_solo_failed))
        solo_failed[couple] = 1;
}

static std::size_t replay_round0_couples(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                         const std::vector<std::vector<PairSpan>>& couple_spans,
                                         const std::vector<std::size_t>& order,
                                         const std::map<PairNameKey, CachedCoupleEntry>& replay_map,
                                         std::vector<CoupleMade>& made, std::vector<char>& replayed_mask,
                                         std::vector<std::string>* round_replayed_nets) {
    std::size_t hits = 0, prior_coupled = 0;
    for (const std::size_t couple : order) {
        const auto it = replay_map.find(couple_name_key(ctx, couple));
        if (it == replay_map.end()) continue;
        if (!try_replay_cached_couple(ctx, bridges, couple_spans, couple, it->second, made[couple])) continue;
        replayed_mask[couple] = 1;
        prior_coupled += made[couple].coupled_spans;
        ++hits;
        if (round_replayed_nets && it->second.from_initial_replay) {
            round_replayed_nets->push_back(it->first.first);
            round_replayed_nets->push_back(it->first.second);
        }
    }
    if (hits > 0)
        tell(ctx, "pair_replay: replayed " + std::to_string(hits) + "/" + std::to_string(order.size()) +
                      " pairs, routing " + std::to_string(order.size() - hits));
    return prior_coupled;
}

static PairRoundOutcome lay_pairs_round(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                        const std::vector<std::vector<PairSpan>>& couple_spans,
                                        const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                        const std::vector<std::size_t>& order, bool first_round,
                                        std::size_t promoted_prefix, std::size_t best_coupled, bool is_last_round,
                                        std::vector<char>& solo_failed,
                                        std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed,
                                        std::map<std::pair<std::size_t, std::size_t>, std::size_t>& span_fail_count,
                                        const std::map<PairNameKey, CachedCoupleEntry>* replay_map,
                                        std::vector<std::string>* round_replayed_nets) {
    const std::vector<std::size_t> suffix_spans = suffix_span_counts(couple_spans, order);
    PairRoundOutcome out;
    out.made.resize(ctx.couples.size());
    out.replayed_mask.assign(ctx.couples.size(), 0);
    std::size_t prior_coupled = (first_round && replay_map != nullptr && !replay_map->empty())
        ? replay_round0_couples(ctx, bridges, couple_spans, order, *replay_map, out.made, out.replayed_mask, round_replayed_nets)
        : 0;
    for (std::size_t order_index = 0; order_index < order.size(); ++order_index) {
        const std::size_t couple = order[order_index];
        const bool in_promoted = !first_round && order_index < promoted_prefix;
        if (out.replayed_mask[couple] == 0) {
            bool hit = false;
            if (!first_round && !in_promoted && replay_map != nullptr) {
                if (const auto it = replay_map->find(couple_name_key(ctx, couple)); it != replay_map->end()) {
                    hit = try_replay_cached_couple(ctx, bridges, couple_spans, couple, it->second, out.made[couple]);
                    if (hit) {
                        out.replayed_mask[couple] = 1;
                        if (round_replayed_nets && it->second.from_initial_replay) {
                            round_replayed_nets->push_back(it->first.first);
                            round_replayed_nets->push_back(it->first.second);
                        }
                    }
                }
            }
            if (!hit)
                out.made[couple] = lay_single_couple_spans(ctx, bridges, couple_spans, pair_global, spec_budget,
                                                           couple, order_index, first_round, solo_failed, solo_span_failed);
            update_round_fail_tracking(out.made[couple], couple, in_promoted, prior_coupled, solo_failed,
                                       solo_span_failed, span_fail_count);
            prior_coupled += out.made[couple].coupled_spans;
        }
        const bool at_promoted_end = !first_round && promoted_prefix > 0 && order_index + 1 == promoted_prefix;
        if (at_promoted_end && prior_coupled == 0) out.promoted_all_zero = true;
        if (!first_round && (at_promoted_end || is_last_round) && prior_coupled + suffix_spans[order_index] <= best_coupled) {
            out.aborted_early = true;
            break;
        }
    }
    return out;
}

static BestPairSnapshot capture_pair_snapshot(const DriverContext& ctx, std::size_t before_items,
                                              const std::vector<char>& pre_present, std::size_t round_idx,
                                              const std::vector<CoupleMade>& cur_made) {
    BestPairSnapshot snap;
    for (std::size_t id = 0; id < before_items; ++id)
        if (pre_present[id] != 0 && !ctx.world.present(id)) snap.removed_pre.push_back(id);
    for (std::size_t id = before_items; id < ctx.world.size(); ++id)
        if (ctx.world.present(id)) snap.added_live.emplace_back(id, ctx.world.item(id));
    snap.made = cur_made;
    snap.states = ctx.states;
    snap.lanes = ctx.setup.search.lanes;
    snap.round = round_idx;
    return snap;
}

static void invalidate_changed_pair_states(DriverContext& ctx, const std::vector<State>& from_states,
                                           const std::vector<State>& to_states) {
    for (std::size_t s = 0; s < to_states.size(); ++s) {
        const State& from = from_states[s];
        const State& to = to_states[s];
        if (from.stubs == to.stubs && from.drops == to.drops && from.done == to.done) continue;
        bool lost_plane_drop = false;
        const std::size_t terms = to.job.terminals.size();
        for (std::size_t t = 0; t < terms; ++t) {
            const bool stub_diff = (t < from.stubs.size() ? from.stubs[t] : std::vector<std::size_t>{}) !=
                                   (t < to.stubs.size() ? to.stubs[t] : std::vector<std::size_t>{});
            const bool drop_diff = (t < from.drops.size() ? from.drops[t] : std::vector<std::size_t>{}) !=
                                   (t < to.drops.size() ? to.drops[t] : std::vector<std::size_t>{});
            const bool from_done = t < from.done.size() && from.done[t] != 0;
            const bool to_done = t < to.done.size() && to.done[t] != 0;
            if (stub_diff || drop_diff || from_done != to_done) ctx.keeper_holder->invalidate(s, t);
            if (to.job.plane && from_done && (!to_done || drop_diff)) lost_plane_drop = true;
        }
        if (lost_plane_drop) {
            for (std::size_t t = 0; t < terms; ++t) ctx.keeper_holder->invalidate(s, t);
        }
    }
}

static void restore_best_pair_snapshot(DriverContext& ctx, BestPairSnapshot& snap, std::vector<CoupleMade>& made,
                                       const std::vector<State>& saved_pair_states) {
    for (const std::size_t id : snap.removed_pre)
        if (ctx.world.present(id)) ctx.world.remove(id);
    std::unordered_map<std::size_t, std::size_t> id_map;
    id_map.reserve(snap.added_live.size());
    for (const auto& [old_id, item] : snap.added_live) id_map[old_id] = ctx.world.add(item);
    auto remap_id = [&](std::size_t& id) {
        if (const auto it = id_map.find(id); it != id_map.end()) id = it->second;
    };
    auto remap_vec = [&](std::vector<std::size_t>& vec) {
        for (std::size_t& id : vec) remap_id(id);
    };
    for (CoupleMade& cm : snap.made) {
        for (PairResult& pr : cm.spans) {
            remap_vec(pr.first_items);
            remap_vec(pr.second_items);
            remap_vec(pr.first_trunk);
            remap_vec(pr.second_trunk);
            for (auto& r : pr.runs) {
                remap_id(r[0]);
                remap_id(r[1]);
            }
        }
    }
    made = std::move(snap.made);
    ctx.states = std::move(snap.states);
    ctx.setup.search.lanes = std::move(snap.lanes);
    invalidate_changed_pair_states(ctx, saved_pair_states, ctx.states);
}

static void remove_pair_result_items(World& world, const PairResult& laid) {
    for (const std::size_t id : laid.first_items)
        if (world.present(id)) world.remove(id);
    for (const std::size_t id : laid.second_items)
        if (world.present(id)) world.remove(id);
}

static bool pair_terminals_connected(const World& world, const State& state) {
    const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals.front().items);
    return std::all_of(state.job.terminals.begin(), state.job.terminals.end(), [&](const Terminal& terminal) {
        return std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) {
            return std::binary_search(reach.begin(), reach.end(), id);
        });
    });
}

static void uncouple_orphan_bridge_copper(State& state, const std::map<std::size_t, std::vector<std::size_t>>& copper,
                                          const std::set<std::size_t>& coupled_terms) {
    for (const auto& [rep, copper_ids] : copper) {
        if (coupled_terms.count(rep) != 0) continue;
        const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
        for (State::Laid& lp : state.paths) {
            if (lp.coupled && lp.trunk_items.empty() &&
                std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                lp.coupled = false;
        }
    }
}

struct CoupleAccum {
    double total_first = 0, total_second = 0, total_coupled = 0, total_loose = 0, total_before = 0;
    std::size_t total_vias = 0, total_bumps = 0;
    std::string missed;
};

static void dedup_coincident_vias(World& world, std::vector<std::size_t>& ids) {
    std::vector<std::size_t> kept;
    kept.reserve(ids.size());
    for (const std::size_t id : ids) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::via) {
            kept.push_back(id);
            continue;
        }
        bool covered = false;
        world.each_meeting(item, [&](std::size_t other_id) {
            if (covered || other_id == id || !world.present(other_id)) return;
            const Item& other = world.item(other_id);
            if (other.kind != ItemKind::via || other.net != item.net) return;
            if (other.shape.core[0] != item.shape.core[0]) return;
            if (other.first > item.first || other.last < item.last) return;
            if (other.drill < item.drill || other.shape.radius < item.shape.radius) return;
            const bool strictly_better = other.first < item.first || other.last > item.last ||
                                         other.drill > item.drill || other.shape.radius > item.shape.radius;
            if (strictly_better || other_id < id) covered = true;
        });
        if (covered) {
            world.remove(id);
        } else {
            kept.push_back(id);
        }
    }
    ids = std::move(kept);
}

static CoupleAccum record_coupled_spans_for_couple(DriverContext& ctx, std::size_t one_idx, State& one, State& two,
                                                   const CoupleMade& entry) {
    CoupleAccum acc;
    for (const PairResult& raw_laid : entry.spans) {
        if (!raw_laid.coupled) {
            remove_pair_result_items(ctx.world, raw_laid);
            acc.missed += (acc.missed.empty() ? "" : "; ") + raw_laid.why;
            continue;
        }
        PairResult laid = raw_laid;
        dedup_coincident_vias(ctx.world, laid.first_items);
        dedup_coincident_vias(ctx.world, laid.second_items);
        ctx.report.coupled_length += laid.coupled_length;
        ctx.report.breakout_length += laid.loose_length;
        acc.total_coupled += laid.coupled_length;
        acc.total_loose += laid.loose_length;
        acc.total_first += laid.first_length;
        acc.total_second += laid.second_length;
        acc.total_before += laid.skew_before;
        acc.total_vias += laid.vias;
        acc.total_bumps += laid.bumps;
        one.paths.push_back({laid.first_items, laid.first_length, laid.vias, true, laid.first_trunk});
        one.items.insert(one.items.end(), laid.first_items.begin(), laid.first_items.end());
        two.paths.push_back({laid.second_items, laid.second_length, laid.vias, true, laid.second_trunk});
        two.items.insert(two.items.end(), laid.second_items.begin(), laid.second_items.end());
        stitch_returns(ctx.world, laid, net_name(ctx, one_idx), ctx.report, *ctx.keeper_holder, &ctx.pair_returns);
    }
    return acc;
}

static void emit_couple_skew_row(DriverContext& ctx, std::size_t one_idx, std::size_t two_idx, const State& one,
                                 const State& two, const CoupleAccum& acc, bool complete) {
    std::ostringstream row;
    row << std::fixed << std::setprecision(2) << net_name(ctx, one_idx) << " " << acc.total_first / layout::constants::nano_scale.value << " mm, "
        << net_name(ctx, two_idx) << " " << acc.total_second / layout::constants::nano_scale.value << " mm, apart by "
        << std::abs(acc.total_first - acc.total_second) / layout::constants::nano_scale.value << " mm";
    const Nm most = ctx.board.skew_of(one.job.net, two.job.net);
    if (acc.total_bumps > 0)
        row << " after " << acc.total_bumps << " bumps on the shorter track (was " << acc.total_before / layout::constants::nano_scale.value << " mm)";
    if (complete && most > 0 && std::abs(acc.total_first - acc.total_second) > static_cast<double>(most)) {
        row << "; OVER the " << layout::to_mm(most) << " mm it is allowed, no room for more bumps";
        ++ctx.report.unmatched_pairs;
    }
    ctx.report.pair_skews.emplace_back(std::abs(acc.total_first - acc.total_second), row.str());
}

static void finalize_single_couple(DriverContext& ctx, std::size_t couple, const PairBridge& bridge,
                                   const std::vector<PairSpan>& spans, const CoupleMade& entry) {
    const std::size_t one_idx = ctx.couples[couple].first, two_idx = ctx.couples[couple].second;
    State& one = ctx.states[one_idx];
    State& two = ctx.states[two_idx];
    if (entry.coupled_spans == 0) {
        for (const PairResult& laid : entry.spans) remove_pair_result_items(ctx.world, laid);
        for (State::Laid& laid : one.paths) laid.coupled = false;
        for (State::Laid& laid : two.paths) laid.coupled = false;
        std::vector<char> fallback_filter(ctx.states.size(), 0);
        fallback_filter[one_idx] = 1;
        fallback_filter[two_idx] = 1;
        prune_dangling(ctx.world, ctx.states, &fallback_filter, nullptr);
        const std::string why = entry.spans.empty() ? std::string("no matched terminals to pair") : entry.spans.front().why;
        ctx.report.loose_pairs.push_back(net_name(ctx, one_idx) + ": " + why);
        return;
    }
    const CoupleAccum acc = record_coupled_spans_for_couple(ctx, one_idx, one, two, entry);
    bool complete = entry.all_coupled &&
                    spans.size() + bridge.first_links + 1 == one.job.terminals.size() &&
                    spans.size() + bridge.second_links + 1 == two.job.terminals.size();
    if (complete && (!pair_terminals_connected(ctx.world, one) || !pair_terminals_connected(ctx.world, two)))
        complete = false;
    emit_couple_skew_row(ctx, one_idx, two_idx, one, two, acc, complete);
    if (complete) {
        ++ctx.report.coupled_pairs;
        ctx.report.coupled_nets.push_back(one.job.net);
        ctx.report.coupled_nets.push_back(two.job.net);
        for (State* state : {&one, &two}) {
            const bool is_one = state == &one;
            state->coupled = true;
            state->outcome.net = state->job.net;
            state->outcome.links = state->job.terminals.size() - 1;
            state->outcome.joined = state->outcome.links;
            state->outcome.length = acc.total_coupled + acc.total_loose / 2 + (is_one ? bridge.first_length : bridge.second_length);
            state->outcome.vias = acc.total_vias + (is_one ? bridge.first_vias : bridge.second_vias);
        }
        return;
    }
    std::set<std::size_t> coupled_terms_one, coupled_terms_two;
    for (std::size_t slot = 0; slot < entry.spans.size() && slot < spans.size(); ++slot) {
        if (!entry.spans[slot].coupled) continue;
        coupled_terms_one.insert(spans[slot].near_first);
        coupled_terms_one.insert(spans[slot].far_first);
        coupled_terms_two.insert(spans[slot].near_second);
        coupled_terms_two.insert(spans[slot].far_second);
    }
    uncouple_orphan_bridge_copper(one, bridge.first_copper, coupled_terms_one);
    uncouple_orphan_bridge_copper(two, bridge.second_copper, coupled_terms_two);
    std::vector<char> partial_filter(ctx.states.size(), 0);
    partial_filter[one_idx] = 1;
    partial_filter[two_idx] = 1;
    prune_dangling(ctx.world, ctx.states, &partial_filter, nullptr);
    ctx.report.loose_pairs.push_back(net_name(ctx, one_idx) + ": " + std::to_string(entry.coupled_spans) + " of " +
                                     std::to_string(entry.spans.size()) + " spans coupled" + (acc.missed.empty() ? "" : "; " + acc.missed));
}

static void plan_full_global(DriverContext& ctx) {
    if (ctx.setup.drops_alone) return;
    std::vector<GlobalNet> planned;
    for (const State& state : ctx.states) {
        if (state.coupled || (state.resumed && whole_state(ctx.world, state))) continue;
        const Net& net_info = ctx.board.nets[static_cast<std::size_t>(state.job.net)];
        const NetClass& nc = ctx.board.rules.classes[net_info.net_class];
        double peak_amps = 0;
        for (const double a : state.amps) peak_amps = std::max(peak_amps, a);
        const Nm outer_w = peak_amps > 0 ? width_for(peak_amps, ctx.board.rules.layers.front().copper, false) : 0;
        const Nm drill = ctx.board.rules.vias[nc.via].drill;
        const std::size_t need_vias = peak_amps > 0 ? vias_for(peak_amps, drill) : 1;
        GlobalNet entry{state.job.net, state.job.plane, {}, std::max(nc.track, outer_w), nc.clearance, need_vias, net_info.bound};
        std::vector<GlobalPin> all_pins(state.job.terminals.size());
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
            const std::vector<std::size_t>& stub = state.stubs[terminal];
            const double pin_amps = terminal < state.amps.size() ? std::abs(state.amps[terminal]) : 0.0;
            const std::size_t pin_vias = pin_amps > 0 ? vias_for(pin_amps, drill) : 1;
            GlobalPin pin{stub.empty() ? state.job.terminals[terminal].centre : centre_of(ctx.world.item(stub.back())), ctx.board.rules.layers.size(), 0, pin_vias};
            for (const std::vector<std::size_t>* ids : {&state.job.terminals[terminal].items, &stub})
                for (const std::size_t id : *ids) {
                    pin.first = std::min(pin.first, ctx.world.item(id).first);
                    pin.last = std::max(pin.last, ctx.world.item(id).last);
                }
            all_pins[terminal] = pin;
            if (state.job.plane && terminal < state.done.size() && state.done[terminal] != 0) continue;
            entry.pins.push_back(pin);
        }
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
            for (const std::size_t tap : state.taps[terminal])
                planned.push_back({state.job.net, false, {all_pins[terminal], {centre_of(ctx.world.item(tap)), ctx.world.item(tap).first, ctx.world.item(tap).last, 1}},
                                   ctx.board.rules.least_track, nc.clearance, 1, false});
        if (!entry.pins.empty()) planned.push_back(std::move(entry));
    }
    const Nm global_via = static_cast<Nm>(std::llround(static_cast<double>(ctx.setup.search.via) * global_via_ratio_for(ctx.board)));
    ctx.global_holder.emplace(plan_global(ctx.world, planned, global_via));
    const GlobalPlan& global = *ctx.global_holder;
    ctx.report.global = global.report.text;
    ctx.report.global_overuse = global.report.overuse.empty() ? 0 : global.report.overuse[global.report.kept - 1];
    ctx.report.crowded_cells = global.report.crowded;
    ctx.setup.search.guide = &global.guide;
    record_part(ctx, "global plan");
    tell(ctx, "global plan in " + std::to_string(global.report.rounds) + " rounds, overuse left " +
              std::to_string(global.report.overuse.empty() ? 0.0 : global.report.overuse.back()));
}

static void rehome_resumed_copper(DriverContext& ctx) {
    if (!(ctx.setup.resume || ctx.setup.negotiable_rails) || !ctx.stated.checkpoint_in.empty()) return;
    std::map<std::size_t, std::string> sensing;
    for (const State& state : ctx.states)
        for (std::size_t index = 0; index < state.sensed.size(); ++index)
            for (const std::size_t id : state.sensed[index]) sensing[id] = ctx.world.item(state.job.terminals[index].items.front()).owner;
    std::set<std::size_t> paired_copper;
    for (const State& state : ctx.states)
        if (state.coupled) paired_copper.insert(state.items.begin(), state.items.end());
    std::vector<std::size_t> loose;
    for (const std::size_t id : ctx.resumed.kept)
        if (paired_copper.count(id) == 0) loose.push_back(id);
    const std::map<std::size_t, std::size_t> moved = rehome(ctx.world, loose, sensing);
    for (State& state : ctx.states) renumber(state, moved);
    ctx.report.resumed = moved.size() + paired_copper.size();
    for (const State& state : ctx.states) ctx.report.resumed_nets += state.items.empty() ? 0 : 1;
    ctx.report.lifted = ctx.resumed.lifted;
}

static RunReport build_pairs_only_report(DriverContext& ctx) {
    for (const Lane& lane : ctx.setup.search.lanes)
        if (std::find(ctx.report.coupled_nets.begin(), ctx.report.coupled_nets.end(), lane.net) == ctx.report.coupled_nets.end())
            ctx.report.lanes.push_back(lane);
    for (const State& state : ctx.states) {
        ctx.report.links += state.coupled ? state.outcome.links : 0;
        ctx.report.joined += state.coupled ? state.outcome.joined : 0;
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
            const bool drop_done = state.job.plane && terminal < state.done.size() && state.done[terminal] != 0;
            ctx.report.terminals.push_back({state.job.net, state.job.terminals[terminal].items.front(), drop_done,
                                            drop_done ? state.drops[terminal]
                                                      : (terminal < state.stubs.size() ? state.stubs[terminal] : std::vector<std::size_t>{})});
        }
    }
    return ctx.report;
}

std::optional<RunReport> finalize_pairs_and_rehome(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                                   const std::vector<std::vector<PairSpan>>& couple_spans,
                                                   const std::vector<std::size_t>& best_order, std::vector<CoupleMade>& made) {
    for (const std::size_t couple : best_order)
        finalize_single_couple(ctx, couple, couple_bridges[couple], couple_spans[couple], made[couple]);
    record_part(ctx, "pairs");
    const bool defer_global = ctx.stated.stop_after == RouteStage::pairs &&
                              is_memory_route_checkpoint(ctx.stated.checkpoint_out);
    if (!ctx.setup.pairs_only && !defer_global) plan_full_global(ctx);
    tell(ctx, "pairs coupled " + std::to_string(ctx.report.coupled_pairs) + " of " + std::to_string(ctx.couples.size()) +
              ", lattice points " + std::to_string(ctx.report.opened));
    ctx.report.held = ctx.keeper_holder->held;
    ctx.report.kept_opened = ctx.keeper_holder->opened;
    ctx.report.held_pins = ctx.keeper_holder->notes;
    ctx.fixed = ctx.world.size();
    rehome_resumed_copper(ctx);
    if (ctx.setup.pairs_only) return build_pairs_only_report(ctx);
    init_active_lanes(ctx, ctx.setup.search.lanes);
    return std::nullopt;
}

static std::set<std::size_t> uncoupled_in(const std::vector<std::size_t>& order, const std::vector<CoupleMade>& made) {
    std::set<std::size_t> out;
    for (const std::size_t couple : order)
        if (!made[couple].all_coupled) out.insert(couple);
    return out;
}

static std::vector<char> present_bitmap(const World& world, std::size_t count) {
    std::vector<char> out(count, 0);
    for (std::size_t id = 0; id < count; ++id) out[id] = world.present(id) ? 1 : 0;
    return out;
}

static void restore_before_pair_round(DriverContext& ctx, std::size_t before_pairs,
                                      const std::vector<State>& saved_pair_states,
                                      const std::vector<Lane>& saved_lanes) {
    ctx.world.rollback(before_pairs);
    invalidate_changed_pair_states(ctx, ctx.states, saved_pair_states);
    ctx.states = saved_pair_states;
    ctx.setup.search.lanes = saved_lanes;
}

static void capture_round_into_replay(const DriverContext& ctx, const std::vector<std::vector<PairSpan>>& couple_spans,
                                      const std::vector<CoupleMade>& made, const std::vector<char>& replayed_mask,
                                      std::map<PairNameKey, CachedCoupleEntry>& working_replay) {
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        if (couple < replayed_mask.size() && replayed_mask[couple] != 0) continue;
        capture_couple_into_map(ctx, couple_spans, couple, made[couple], working_replay);
    }
}

static std::map<PairNameKey, CachedCoupleEntry> seed_working_replay(
    const std::map<PairNameKey, CachedCoupleEntry>* initial_replay) {
    std::map<PairNameKey, CachedCoupleEntry> out;
    if (!initial_replay) return out;
    out = *initial_replay;
    for (auto& [nk, entry] : out) entry.from_initial_replay = true;
    return out;
}

static std::vector<CoupleMade> run_pair_rounds_pass(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                                    const std::vector<std::vector<PairSpan>>& couple_spans,
                                                    const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                                    std::vector<std::size_t>& best_order, std::size_t laying,
                                                    std::vector<char>& solo_failed,
                                                    std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed,
                                                    const std::map<PairNameKey, CachedCoupleEntry>* initial_replay,
                                                    std::vector<std::string>& best_replayed_nets) {
    const std::size_t before_pairs = ctx.world.mark(), before_items = ctx.world.size();
    const std::vector<char> pre_present = present_bitmap(ctx.world, before_items);
    const std::vector<State> saved_pair_states = ctx.states;
    const std::vector<Lane> saved_lanes = ctx.setup.search.lanes;
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> span_fail_count;
    std::map<PairNameKey, CachedCoupleEntry> working_replay = seed_working_replay(initial_replay);
    const auto* round0_replay = initial_replay ? &working_replay : nullptr;
    std::vector<std::size_t> order = best_order;
    tell(ctx, "pair_round 0 start (" + std::to_string(order.size()) + " pairs)");
    const std::size_t max_rounds = static_cast<std::size_t>(constants::pair_rounds.value);
    PairRoundOutcome round0_out = lay_pairs_round(ctx, couple_bridges, couple_spans, pair_global, spec_budget, order, true,
                                                  0, 0, max_rounds <= 1, solo_failed, solo_span_failed, span_fail_count,
                                                  round0_replay, &best_replayed_nets);
    std::vector<CoupleMade> made = std::move(round0_out.made);
    std::size_t best = coupled_in(made), best_round = 0, last_round = 0;
    if (max_rounds > 1 && best < laying)
        capture_round_into_replay(ctx, couple_spans, made, round0_out.replayed_mask, working_replay);
    std::optional<BestPairSnapshot> best_snap;
    tell(ctx, "pair_round 0 done (" + std::to_string(best) + "/" + std::to_string(laying) + " spans)");
    std::vector<std::vector<std::size_t>> tried{order};
    for (std::size_t round = 1; round < max_rounds && coupled_in(made) < laying; ++round) {
        const auto split_it = std::stable_partition(order.begin(), order.end(), [&](std::size_t couple) { return !made[couple].all_coupled; });
        const std::size_t promoted_prefix = static_cast<std::size_t>(std::distance(order.begin(), split_it));
        const std::set<std::size_t> prev_uncoupled(order.begin(), split_it);
        if (std::find(tried.begin(), tried.end(), order) != tried.end()) break;
        tried.push_back(order);
        if (!best_snap) best_snap = capture_pair_snapshot(ctx, before_items, pre_present, 0, made);
        restore_before_pair_round(ctx, before_pairs, saved_pair_states, saved_lanes);
        tell(ctx, "pair_round " + std::to_string(round) + " start");
        std::vector<std::string> round_replayed;
        PairRoundOutcome round_out = lay_pairs_round(ctx, couple_bridges, couple_spans, pair_global, spec_budget, order, false,
                                                     promoted_prefix, best, round + 1 == max_rounds, solo_failed,
                                                     solo_span_failed, span_fail_count, &working_replay, &round_replayed);
        made = std::move(round_out.made);
        last_round = round;
        ++ctx.report.pair_rounds;
        const std::size_t cur_coupled = coupled_in(made);
        tell(ctx, "pair_round " + std::to_string(round) + " done (" + std::to_string(cur_coupled) + "/" + std::to_string(laying) + " spans)");
        if (round_out.promoted_all_zero) break;
        if (round_out.aborted_early) { for (std::size_t idx = promoted_prefix; idx < order.size(); ++idx) made[order[idx]].all_coupled = true; continue; }
        if (round + 1 < max_rounds && cur_coupled < laying)
            capture_round_into_replay(ctx, couple_spans, made, round_out.replayed_mask, working_replay);
        if (cur_coupled > best) {
            best = cur_coupled; best_order = order; best_round = round; best_replayed_nets = std::move(round_replayed);
            if (best < laying) best_snap = capture_pair_snapshot(ctx, before_items, pre_present, round, made);
        } else if (uncoupled_in(order, made) == prev_uncoupled) break;
    }
    if (last_round != best_round && best_snap) {
        restore_before_pair_round(ctx, before_pairs, saved_pair_states, saved_lanes);
        restore_best_pair_snapshot(ctx, *best_snap, made, saved_pair_states);
    }
    return made;
}

static std::vector<CoupleMade> run_pair_rounds(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                               const std::vector<std::vector<PairSpan>>& couple_spans,
                                               const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                               std::vector<std::size_t>& best_order, std::size_t laying,
                                               std::vector<char>& solo_failed,
                                               std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed) {
    const bool use_cache = tls_pair_replay.allow_replay || tls_pair_replay.record_cache;
    const std::optional<PairReplayBoardKey> board_key = use_cache ? std::optional<PairReplayBoardKey>{compute_board_replay_key(ctx)} : std::nullopt;
    const std::optional<PairReplayBoardCache> cached =
        (tls_pair_replay.allow_replay && board_key) ? lookup_board_replay_cache(*board_key) : std::nullopt;
    const std::size_t before_pairs = ctx.world.mark(), before_items = ctx.world.size();
    const std::vector<char> pre_present = present_bitmap(ctx.world, before_items);
    const std::vector<State> saved_pair_states = ctx.states;
    const std::vector<Lane> saved_lanes = ctx.setup.search.lanes;
    const std::vector<std::size_t> initial_order = best_order;
    std::vector<std::string> replayed_nets;
    std::vector<CoupleMade> made = run_pair_rounds_pass(ctx, couple_bridges, couple_spans, pair_global, spec_budget,
                                                        best_order, laying, solo_failed, solo_span_failed,
                                                        cached ? &cached->couples : nullptr, replayed_nets);
    const std::size_t ws_coupled = coupled_in(made);
    if (cached && !replayed_nets.empty() && ws_coupled < laying && ws_coupled < cached->coupled_spans) {
        tell(ctx, "pair_replay: warm-start coupled " + std::to_string(ws_coupled) + " < cached " +
                      std::to_string(cached->coupled_spans) + "; retrying clean pair rounds");
        BestPairSnapshot ws_snap = capture_pair_snapshot(ctx, before_items, pre_present, 0, made);
        const std::vector<std::size_t> ws_order = best_order;
        restore_before_pair_round(ctx, before_pairs, saved_pair_states, saved_lanes);
        best_order = initial_order;
        solo_failed.assign(ctx.couples.size(), 0);
        solo_span_failed.clear();
        std::vector<std::string> clean_replayed;
        std::vector<CoupleMade> clean_made = run_pair_rounds_pass(ctx, couple_bridges, couple_spans, pair_global, spec_budget,
                                                                  best_order, laying, solo_failed, solo_span_failed,
                                                                  nullptr, clean_replayed);
        if (coupled_in(clean_made) >= ws_coupled) {
            made = std::move(clean_made);
            replayed_nets.clear();
        } else {
            restore_before_pair_round(ctx, before_pairs, saved_pair_states, saved_lanes);
            restore_best_pair_snapshot(ctx, ws_snap, made, saved_pair_states);
            best_order = ws_order;
        }
    }
    tls_pair_replay.hits = replayed_nets.size() / 2;
    tls_pair_replay.replayed_nets = std::move(replayed_nets);
    if (tls_pair_replay.record_cache && board_key)
        store_board_replay_cache(ctx, *board_key, couple_spans, made, coupled_in(made));
    return made;
}

std::optional<RunReport> run_pairs_and_global_stage(DriverContext& ctx) {
    Keeper& keeper = *ctx.keeper_holder;
    ctx.report.guarded = guard_straddled(ctx.world, ctx.states, ctx.couples, ctx.setup.search, keeper);
    const std::vector<PairBridge> couple_bridges = bridge_redundant_pair_pads(ctx.world, ctx.states, ctx.couples, ctx.settled, ctx.setup.search, keeper, ctx.report.opened);
    std::vector<std::vector<PairSpan>> couple_spans(ctx.couples.size());
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple)
        couple_spans[couple] = pair_spans(ctx.board, ctx.states[ctx.couples[couple].first].job, ctx.states[ctx.couples[couple].second].job, &couple_bridges[couple]);
    const std::optional<GlobalPlan> pair_global = build_pair_global(ctx, couple_bridges, couple_spans);
    std::vector<char> solo_failed(ctx.couples.size(), 0);
    std::set<std::pair<std::size_t, std::size_t>> solo_span_failed;
    const std::size_t spec_budget = std::max<std::size_t>(
        static_cast<std::size_t>(constants::budget_floor.value),
        static_cast<std::size_t>(constants::search_budget.value) / static_cast<std::size_t>(constants::pair_retry_budget_div.value));
    std::vector<std::size_t> best_order;
    std::size_t laying = 0;
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        if (!ctx.settled[couple]) {
            best_order.push_back(couple);
            laying += couple_spans[couple].size();
        }
    }
    std::vector<CoupleMade> made = run_pair_rounds(ctx, couple_bridges, couple_spans, pair_global, spec_budget,
                                                   best_order, laying, solo_failed, solo_span_failed);
    return finalize_pairs_and_rehome(ctx, couple_bridges, couple_spans, best_order, made);
}

}
