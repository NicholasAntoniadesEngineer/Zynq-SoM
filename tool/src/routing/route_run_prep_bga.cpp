#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant bga_fanout_min_pads{"bga_fanout_min_pads", 16, "pads", "policy",
    "minimum single-layer SMD pad count required for a component to qualify as a two-dimensional ball grid array"};
constexpr NamedConstant bga_fanout_min_pitch_nm{"bga_fanout_min_pitch_nm", 250000, "nm", "policy",
    "minimum modal nearest-neighbor pad pitch for a two-dimensional ball grid array"};
constexpr NamedConstant bga_fanout_max_pitch_nm{"bga_fanout_max_pitch_nm", 850000, "nm", "policy",
    "maximum modal nearest-neighbor pad pitch for a two-dimensional ball grid array"};
constexpr NamedConstant bga_fanout_min_inner_names{"bga_fanout_min_inner_names", 4, "pads", "policy",
    "minimum distinct compact inner pad names strictly inside the outer perimeter ring of a two-dimensional array"};
constexpr NamedConstant bga_fanout_max_compact_pad_nm{"bga_fanout_max_compact_pad_nm", 1000000, "nm", "policy",
    "maximum bounding span for a compact ball pad inside a two-dimensional array"};
constexpr NamedConstant bga_fanout_pitch_bucket_nm{"bga_fanout_pitch_bucket_nm", 5000, "nm", "geometry",
    "quantization bucket width used to compute modal nearest-neighbor pitch across array pads"};
constexpr NamedConstant bga_fanout_cluster_divisor{"bga_fanout_cluster_divisor", 3, "ratio", "geometry",
    "pitch divisor controlling row and column cluster snapping tolerance"};
constexpr NamedConstant bga_fanout_vippo_min_ring{"bga_fanout_vippo_min_ring", 2, "rings", "policy",
    "minimum perimeter ring depth for non-plane signal array balls to receive pre-placed center via-in-pad stubs"};
constexpr NamedConstant bga_fanout_pair_guard_nm{"bga_fanout_pair_guard_nm", 1200000, "nm", "policy",
    "planar distance from any differential-pair pad within which non-plane signal array via-in-pad stubs are suppressed"};
constexpr NamedConstant bga_fanout_fine_pitch_nm{"bga_fanout_fine_pitch_nm", 650000, "nm", "policy",
    "maximum modal array pitch eligible for ring-one centerline breakout stubs when via-in-pad does not fit"};
[[maybe_unused]] constexpr std::array route_run_prep_bga_local_registry{
    bga_fanout_min_pads, bga_fanout_min_pitch_nm, bga_fanout_max_pitch_nm, bga_fanout_min_inner_names,
    bga_fanout_max_compact_pad_nm, bga_fanout_pitch_bucket_nm, bga_fanout_cluster_divisor,
    bga_fanout_vippo_min_ring, bga_fanout_pair_guard_nm, bga_fanout_fine_pitch_nm};

struct BgaPad {
    std::size_t id = 0;
    Point centre{};
    Nm max_span = 0;
    bool compact = false;
    std::size_t r_idx = 0;
    std::size_t c_idx = 0;
    std::size_t ring = 0;
};

struct BgaPart {
    std::string name;
    Nm pitch = 0;
    std::vector<Nm> cols;
    std::vector<Nm> rows;
    std::vector<BgaPad> balls;
};

struct VippoCandidate {
    std::size_t state_idx = 0;
    std::size_t term_idx = 0;
    std::size_t pad_id = 0;
    Point centre{};
    std::size_t ring = 0;
};

Nm modal_pitch(const std::vector<BgaPad>& pads) {
    const double bucket_d = bga_fanout_pitch_bucket_nm.value;
    const Nm bucket_nm = static_cast<Nm>(bucket_d);
    std::map<Nm, std::size_t> freq;
    for (std::size_t i = 0; i < pads.size(); ++i) {
        double best = std::numeric_limits<double>::infinity();
        for (std::size_t j = 0; j < pads.size(); ++j) {
            if (i == j) continue;
            const double d = length_of(pads[i].centre, pads[j].centre);
            if (d > 0.0 && d < best) best = d;
        }
        if (!std::isfinite(best)) continue;
        const Nm q = static_cast<Nm>(std::llround(best / bucket_d)) * bucket_nm;
        ++freq[q];
    }
    Nm mode = 0;
    std::size_t best_count = 0;
    for (const auto& [pitch, count] : freq) {
        if (count > best_count) {
            best_count = count;
            mode = pitch;
        }
    }
    return mode;
}

std::vector<Nm> cluster_axis(std::vector<Nm> vals, Nm tol) {
    std::vector<Nm> out;
    if (vals.empty()) return out;
    std::sort(vals.begin(), vals.end());
    std::size_t start = 0;
    while (start < vals.size()) {
        std::size_t stop = start + 1;
        __int128 sum = vals[start];
        while (stop < vals.size() && vals[stop] - vals[start] <= tol) {
            sum += vals[stop];
            ++stop;
        }
        out.push_back(static_cast<Nm>(sum / static_cast<__int128>(stop - start)));
        start = stop;
    }
    return out;
}

std::size_t nearest_axis_index(const std::vector<Nm>& axis, Nm v) {
    std::size_t best = 0;
    Nm best_d = std::abs(axis[0] - v);
    for (std::size_t i = 1; i < axis.size(); ++i) {
        const Nm d = std::abs(axis[i] - v);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

std::optional<BgaPart> classify_bga_part(const Board& board, const std::string& name, const std::vector<std::size_t>& ids) {
    if (ids.size() < static_cast<std::size_t>(bga_fanout_min_pads.value)) return std::nullopt;
    const Nm max_compact = static_cast<Nm>(bga_fanout_max_compact_pad_nm.value);
    std::vector<BgaPad> pads;
    pads.reserve(ids.size());
    Nm x0 = std::numeric_limits<Nm>::max(), x1 = std::numeric_limits<Nm>::min();
    Nm y0 = std::numeric_limits<Nm>::max(), y1 = std::numeric_limits<Nm>::min();
    for (const std::size_t id : ids) {
        const Item& item = board.fixed[id];
        const Box b = item.shape.bound();
        const Point c = centre_of(item);
        const Nm span = std::max(b.x1 - b.x0, b.y1 - b.y0);
        x0 = std::min(x0, c.x);
        x1 = std::max(x1, c.x);
        y0 = std::min(y0, c.y);
        y1 = std::max(y1, c.y);
        pads.push_back({id, c, span, span <= max_compact, 0, 0, 0});
    }
    const Nm pitch = modal_pitch(pads);
    if (pitch < static_cast<Nm>(bga_fanout_min_pitch_nm.value) || pitch > static_cast<Nm>(bga_fanout_max_pitch_nm.value))
        return std::nullopt;
    std::set<std::string> inner_names;
    std::vector<Nm> xs, ys;
    for (const BgaPad& p : pads) {
        if (!p.compact) continue;
        xs.push_back(p.centre.x);
        ys.push_back(p.centre.y);
        if (x0 + pitch / 2 < p.centre.x && p.centre.x < x1 - pitch / 2 &&
            y0 + pitch / 2 < p.centre.y && p.centre.y < y1 - pitch / 2)
            inner_names.insert(board.fixed[p.id].owner);
    }
    if (inner_names.size() < static_cast<std::size_t>(bga_fanout_min_inner_names.value)) return std::nullopt;
    const Nm tol = std::max<Nm>(1, pitch / static_cast<Nm>(bga_fanout_cluster_divisor.value));
    BgaPart part{name, pitch, cluster_axis(std::move(xs), tol), cluster_axis(std::move(ys), tol), {}};
    if (part.cols.size() < 2 || part.rows.size() < 2) return std::nullopt;
    const std::size_t max_c = part.cols.size() - 1;
    const std::size_t max_r = part.rows.size() - 1;
    for (BgaPad p : pads) {
        if (!p.compact) continue;
        p.c_idx = nearest_axis_index(part.cols, p.centre.x);
        p.r_idx = nearest_axis_index(part.rows, p.centre.y);
        p.ring = std::min({p.r_idx, max_r - p.r_idx, p.c_idx, max_c - p.c_idx});
        part.balls.push_back(p);
    }
    return part;
}

std::vector<BgaPart> detect_bga_parts(const Board& board) {
    std::map<std::string, std::vector<std::size_t>> grouped;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad || item.first != item.last) continue;
        const std::string part = item.owner.substr(0, item.owner.find('.'));
        if (!part.empty()) grouped[part].push_back(id);
    }
    std::vector<BgaPart> out;
    for (const auto& [name, ids] : grouped) {
        if (auto bga = classify_bga_part(board, name, ids)) out.push_back(std::move(*bga));
    }
    return out;
}

bool single_layer_locked(const Board& board, int net) {
    const auto& nl = board.nets[static_cast<std::size_t>(net)].layers;
    if (nl.empty()) return false;
    std::size_t sig_layers = 0;
    for (std::size_t l = 0; l < board.rules.layers.size(); ++l)
        if (board.rules.layers[l].kind == LayerKind::signal && board.routable(net, l)) ++sig_layers;
    return sig_layers == 1;
}

bool near_pair_pad(const std::vector<Point>& pair_centers, Point pt) {
    const double guard = bga_fanout_pair_guard_nm.value;
    return std::any_of(pair_centers.begin(), pair_centers.end(), [&](Point p) { return length_of(pt, p) <= guard; });
}

bool lands_on_plane_net(const World& world, const Item& probe, const NetClass& entry) {
    const Board& board = world.board();
    const Point at = probe.shape.core[0];
    for (std::size_t layer = probe.first; layer <= probe.last; ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(probe.net) &&
            on.holds(probe.net, at, probe.shape.radius + entry.clearance, world.plane(layer)) &&
            world.lands_on_main_plane(layer, probe))
            return true;
    }
    return false;
}

bool try_place_bga_vippo(World& world, const SearchSetup& setup, State& state, std::size_t term_idx,
                         const Item& pad, Point centre, Stubs& made) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const ViaKind& vk = board.rules.vias[entry.via];
    const Item probe = via(board, pad.net, centre);
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm min_inset = std::max(vip_inset, static_cast<Nm>(vip_min_inset.value));
    if (!contains_disc(pad.shape, centre, probe.shape.radius + min_inset)) return false;
    if (state.job.plane && !lands_on_plane_net(world, probe, entry)) return false;
    if (!within(probe.shape, board.outline, board.rules.edge_clearance) || has_same_via(world, probe) ||
        world.has_conflict(probe) || !world.via_connects_plane(probe) || !world.pierces_safely(probe) ||
        !world.pours_admit(probe) || !world.has_pad_mask_dam(probe, dam, min_inset) ||
        !via_vip_inset_ok(world, probe, min_inset))
        return false;
    const std::size_t mark = world.mark();
    const std::size_t via_id = world.add(probe);
    const std::vector<std::size_t> added{via_id};
    if (!laid_sound(world, mark, added)) return false;
    ++made.laid;
    ++made.drilled;
    const bool bulk_multi = state.job.plane && net_entry.bulk && !state.amps.empty() &&
                            state.amps[term_idx] >= constants::power_redundant_via_amps.value;
    const bool single_amp = state.amps.empty() || state.amps[term_idx] <= via_amps(vk.drill);
    if (state.job.plane && !bulk_multi && single_amp) {
        state.done[term_idx] = 1;
        state.drops[term_idx] = added;
        state.items.push_back(via_id);
        ++state.outcome.joined;
        ++state.outcome.vias;
    } else {
        state.stubs[term_idx].push_back(via_id);
    }
    return true;
}

Nm adjacent_channel_coord(const std::vector<Nm>& axis, std::size_t idx, int dir, Nm pitch, Nm tol) {
    const Nm base = axis[idx];
    if (dir < 0 && idx > 0 && base - axis[idx - 1] <= pitch + tol) return (axis[idx - 1] + base) / 2;
    if (dir > 0 && idx + 1 < axis.size() && axis[idx + 1] - base <= pitch + tol) return (base + axis[idx + 1]) / 2;
    return base + static_cast<Nm>(dir) * (pitch / 2);
}

bool try_breakout_segments(World& world, State& state, std::size_t term_idx, const Item& pad,
                           Point mid_pt, Point out_pt, Nm rad, Keeper& keeper, Stubs& made) {
    const Board& board = world.board();
    const Item seg1{ItemKind::track, pad.net, pad.first, pad.first, capsule(centre_of(pad), mid_pt, rad), 0, {}, 0};
    const Item seg2{ItemKind::track, pad.net, pad.first, pad.first, capsule(mid_pt, out_pt, rad), 0, {}, 0};
    if (!within(seg1.shape, board.outline, board.rules.edge_clearance) ||
        !within(seg2.shape, board.outline, board.rules.edge_clearance) ||
        world.has_conflict(seg1) || world.has_conflict(seg2) ||
        track_crosses_split(board, seg1) || track_crosses_split(board, seg2))
        return false;
    const auto place = [&]() -> std::vector<std::size_t> {
        if (world.has_conflict(seg1) || world.has_conflict(seg2)) return {};
        const std::size_t mark = world.mark();
        const std::vector<std::size_t> added{world.add(seg1), world.add(seg2)};
        return laid_sound(world, mark, added) ? added : std::vector<std::size_t>{};
    };
    const std::vector<std::size_t> laid = keeper.lay(world, place);
    if (laid.empty()) return false;
    state.stubs[term_idx].insert(state.stubs[term_idx].end(), laid.begin(), laid.end());
    ++made.laid;
    return true;
}

bool try_fine_pitch_breakout(World& world, const SearchSetup& setup, const BgaPart& bga, const BgaPad& ball,
                             State& state, std::size_t term_idx, Keeper& keeper, Stubs& made) {
    const Board& board = world.board();
    const Item& pad = board.fixed[ball.id];
    const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm via_r = board.rules.vias[entry.via].pad / 2;
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm min_inset = std::max(vip_inset, static_cast<Nm>(vip_min_inset.value));
    if (board.rules.pad_vias && contains_disc(pad.shape, ball.centre, via_r + min_inset)) return false;
    const Nm width = std::max(stub_floor_width(board, entry), net_entry.min_track);
    const Nm rad = (width + 1) / 2;
    const Nm tol = std::max<Nm>(1, bga.pitch / static_cast<Nm>(bga_fanout_cluster_divisor.value));
    const Nm mid_x = (bga.cols.front() + bga.cols.back()) / 2;
    const Nm mid_y = (bga.rows.front() + bga.rows.back()) / 2;
    const std::size_t max_r = bga.rows.size() - 1;
    const std::size_t max_c = bga.cols.size() - 1;
    const auto try_y_side = [&](Nm dy, Nm edge_y) {
        const int first_s = ball.centre.x >= mid_x ? 1 : -1;
        for (const int s : {first_s, -first_s}) {
            const Nm ch_x = adjacent_channel_coord(bga.cols, ball.c_idx, s, bga.pitch, tol);
            const Point mid_pt{ch_x, ball.centre.y + dy * std::abs(ch_x - ball.centre.x)};
            const Point out_pt{ch_x, edge_y + dy * bga.pitch};
            if (try_breakout_segments(world, state, term_idx, pad, mid_pt, out_pt, rad, keeper, made)) return true;
        }
        return false;
    };
    const auto try_x_side = [&](Nm dx, Nm edge_x) {
        const int first_s = ball.centre.y >= mid_y ? 1 : -1;
        for (const int s : {first_s, -first_s}) {
            const Nm ch_y = adjacent_channel_coord(bga.rows, ball.r_idx, s, bga.pitch, tol);
            const Point mid_pt{ball.centre.x + dx * std::abs(ch_y - ball.centre.y), ch_y};
            const Point out_pt{edge_x + dx * bga.pitch, ch_y};
            if (try_breakout_segments(world, state, term_idx, pad, mid_pt, out_pt, rad, keeper, made)) return true;
        }
        return false;
    };
    if (ball.r_idx == 1 && try_y_side(-1, bga.rows.front())) return true;
    if (ball.r_idx + 1 == max_r && try_y_side(1, bga.rows.back())) return true;
    if (ball.c_idx == 1 && try_x_side(-1, bga.cols.front())) return true;
    if (ball.c_idx + 1 == max_c && try_x_side(1, bga.cols.back())) return true;
    return false;
}

std::map<std::size_t, std::pair<std::size_t, std::size_t>> index_single_pad_terms(const std::vector<State>& states) {
    std::map<std::size_t, std::pair<std::size_t, std::size_t>> pad_to_term;
    for (std::size_t si = 0; si < states.size(); ++si) {
        const State& st = states[si];
        for (std::size_t ti = 0; ti < st.job.terminals.size(); ++ti) {
            const Terminal& term = st.job.terminals[ti];
            if (term.items.size() != 1) continue;
            if (!st.stubs[ti].empty() || (st.job.plane && st.done[ti]) || (!st.held.empty() && st.held[ti])) continue;
            if (!st.taps.empty() && !st.taps[ti].empty()) continue;
            pad_to_term.emplace(term.items.front(), std::make_pair(si, ti));
        }
    }
    return pad_to_term;
}

}

static void add_bga_vippo_guard_lanes(const World& world, const std::vector<BgaPart>& bgas,
                                      const std::map<std::size_t, std::pair<std::size_t, std::size_t>>& pad_to_term,
                                      const std::vector<State>& states, const std::set<int>& paired,
                                      std::vector<Lane>& lanes) {
    const Board& board = world.board();
    if (!board.rules.pad_vias) return;
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    for (const BgaPart& bga : bgas) {
        for (const BgaPad& ball : bga.balls) {
            const auto found = pad_to_term.find(ball.id);
            if (found == pad_to_term.end()) continue;
            const auto [si, ti] = found->second;
            const State& st = states[si];
            const int net = st.job.net;
            if (net == no_net || st.job.plane || st.coupled || paired.count(net) != 0) continue;
            if (ti < st.stubs.size() && !st.stubs[ti].empty()) continue;
            if (single_layer_locked(board, net)) continue;
            const Item& pad = board.fixed[ball.id];
            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
            const ViaKind& vk = board.rules.vias[entry.via];
            if (!contains_disc(pad.shape, ball.centre, vk.pad / 2 + vip_inset)) continue;
            const Item probe = via(board, net, ball.centre);
            if (!within(probe.shape, board.outline, board.rules.edge_clearance) || !world.clear_of(probe)) continue;
            const Nm keep = std::max(vk.pad / 2 + entry.clearance, vk.drill / 2 + board.rules.hole_clearance) +
                            board.rules.least_track / 2;
            const Box box{ball.centre.x - keep, ball.centre.y - keep, ball.centre.x + keep, ball.centre.y + keep};
            for (std::size_t layer = vk.first; layer <= vk.last && layer < board.rules.layers.size(); ++layer) {
                if (layer == pad.first || board.rules.layers[layer].kind != LayerKind::signal) continue;
                lanes.push_back({box, layer, net, ball.id, ball.centre});
            }
        }
    }
}

void lay_bga_fanout(World& world, const SearchSetup& setup, std::vector<State>& states,
                    const std::set<int>& paired, Keeper& keeper, std::vector<Lane>& lanes, Stubs& made) {
    const Board& board = world.board();
    const std::vector<BgaPart> bgas = detect_bga_parts(board);
    if (bgas.empty()) return;
    const auto pad_to_term = index_single_pad_terms(states);
    std::vector<Point> pair_centers;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && paired.count(item.net) != 0) pair_centers.push_back(centre_of(item));
    if (board.rules.pad_vias) {
        std::vector<VippoCandidate> plane_cands, sig_cands;
        const std::size_t min_sig_ring = static_cast<std::size_t>(bga_fanout_vippo_min_ring.value);
        for (const BgaPart& bga : bgas) {
            for (const BgaPad& ball : bga.balls) {
                const auto found = pad_to_term.find(ball.id);
                if (found == pad_to_term.end()) continue;
                const auto [si, ti] = found->second;
                const State& st = states[si];
                const int net = st.job.net;
                if (net == no_net || paired.count(net) != 0) continue;
                if (st.job.plane) {
                    plane_cands.push_back({si, ti, ball.id, ball.centre, ball.ring});
                } else if (ball.ring >= min_sig_ring && !near_pair_pad(pair_centers, ball.centre) &&
                           !single_layer_locked(board, net)) {
                    sig_cands.push_back({si, ti, ball.id, ball.centre, ball.ring});
                }
            }
        }
        const auto by_ring_desc = [](const VippoCandidate& a, const VippoCandidate& b) {
            return a.ring != b.ring ? a.ring > b.ring : a.pad_id < b.pad_id;
        };
        std::sort(plane_cands.begin(), plane_cands.end(), by_ring_desc);
        std::sort(sig_cands.begin(), sig_cands.end(), by_ring_desc);
        for (const VippoCandidate& c : plane_cands)
            if (try_place_bga_vippo(world, setup, states[c.state_idx], c.term_idx, board.fixed[c.pad_id], c.centre, made))
                keeper.invalidate(c.state_idx, c.term_idx);
        for (const VippoCandidate& c : sig_cands)
            if (try_place_bga_vippo(world, setup, states[c.state_idx], c.term_idx, board.fixed[c.pad_id], c.centre, made))
                keeper.invalidate(c.state_idx, c.term_idx);
    }
    const Nm fine_limit = static_cast<Nm>(bga_fanout_fine_pitch_nm.value);
    for (const BgaPart& bga : bgas) {
        if (bga.pitch > fine_limit) continue;
        for (const BgaPad& ball : bga.balls) {
            if (ball.ring != 1) continue;
            const auto found = pad_to_term.find(ball.id);
            if (found == pad_to_term.end()) continue;
            const auto [si, ti] = found->second;
            State& st = states[si];
            if (paired.count(st.job.net) != 0 || !st.stubs[ti].empty() || (st.job.plane && st.done[ti])) continue;
            try_fine_pitch_breakout(world, setup, bga, ball, st, ti, keeper, made);
        }
    }
    add_bga_vippo_guard_lanes(world, bgas, pad_to_term, states, paired, lanes);
}

}
