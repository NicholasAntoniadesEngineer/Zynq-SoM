#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

static bool try_replace_via_with_bridges(CleanupSession& session, std::size_t id, std::size_t idx,
                                         const Item& item, std::size_t on,
                                         const std::vector<std::size_t>& met) {
    World& world = session.world;
    const Board& board = session.board;
    const Point c = item.shape.core[0];
    std::vector<Item> bridges;
    for (const std::size_t other_id : met) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (other.net != session.net || other.kind == ItemKind::keepout ||
            !NetAudit::compatible(item, other) || other.first > on || on > other.last)
            continue;
        Point pt = centre_of(other);
        Nm rad = std::min(item.shape.radius, (session.audit.entry.track + 1) / 2);
        if (other.kind == ItemKind::track && other.shape.count >= 2) {
            pt = length_of(c, other.shape.core[0]) <= length_of(c, other.shape.core[1])
                     ? other.shape.core[0]
                     : other.shape.core[1];
            rad = std::min(item.shape.radius, other.shape.radius);
        }
        rad = std::max(rad, (stub_floor_width(board, session.audit.entry) + 1) / 2);
        if (pt == c) continue;
        bridges.push_back(Item{ItemKind::track, session.net, on, on, capsule(c, pt, rad),
                               0, item.owner, 0, item.sense, 0});
    }
    if (bridges.empty()) return false;
    const std::size_t bridge_mark = world.mark();
    world.remove(id);
    bool ok = true;
    std::vector<std::size_t> laid;
    for (const Item& bridge : bridges) {
        if (!item_placeable(world, bridge)) {
            ok = false;
            break;
        }
        laid.push_back(world.add(bridge));
    }
    std::vector<std::size_t> affected{id};
    affected.insert(affected.end(), laid.begin(), laid.end());
    if (ok && session.audit.net_sound_for(affected)) {
        session.audit.inherit_terms(id, laid);
        session.record_gone(id, idx);
        session.record_extra(laid);
        ++session.changes;
        session.state_changed = true;
        return true;
    }
    world.rollback(bridge_mark);
    return false;
}

static bool prune_dangling_via(CleanupSession& session, std::size_t id, std::size_t idx,
                               const Item& item, bool is_coupled_item) {
    World& world = session.world;
    const Board& board = session.board;
    std::set<std::size_t> layers_hit;
    if (!item.sense) {
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            if (board.rules.layers[layer].kind == LayerKind::plane &&
                board.rules.layers[layer].carries(session.net) &&
                board.rules.layers[layer].holds(session.net, item.shape.core[0], item.shape.radius, world.plane(layer)))
                layers_hit.insert(layer);
        }
    }
    const std::vector<std::size_t> met = world.meeting(item);
    for (const std::size_t other_id : met) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (other.net != session.net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other))
            continue;
        for (std::size_t layer = std::max(item.first, other.first); layer <= std::min(item.last, other.last); ++layer)
            layers_hit.insert(layer);
    }
    if (layers_hit.size() > 1) return false;
    const std::size_t mark = world.mark();
    world.remove(id);
    if (session.audit.net_sound_for({id})) {
        session.record_gone(id, idx, true);
        ++session.changes;
        session.state_changed = true;
        return true;
    }
    world.rollback(mark);
    if (!is_coupled_item && layers_hit.size() == 1 &&
        board.rules.layers[*layers_hit.begin()].kind == LayerKind::signal) {
        return try_replace_via_with_bridges(session, id, idx, item, *layers_hit.begin(), met);
    }
    return false;
}

static bool is_stacked_duplicate_track(const World& world, int net, std::size_t id, const Item& item,
                                       const std::vector<std::size_t>& neighbors) {
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const Shape item_line = capsule(p0, p1, 0);
    for (const std::size_t other_id : neighbors) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (!is_compat_track(other, net, item.first, item, false)) continue;
        const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
        const Shape other_line = capsule(q0, q1, 0);
        if (!touching(disc(p0, 1), other_line) || !touching(disc(p1, 1), other_line)) continue;
        const bool col = cross128(q0, q1, p0) == 0 && cross128(q0, q1, p1) == 0;
        if (other.shape.radius >= item.shape.radius ||
            (col && !(touching(disc(q0, 1), item_line) && touching(disc(q1, 1), item_line))))
            return true;
    }
    return false;
}

static std::vector<std::size_t> track_end_anchors(const World& world, const Board& board, int net,
                                                  std::size_t id, const Item& item, Point end,
                                                  const std::vector<std::size_t>& neighbors,
                                                  std::size_t total_compat) {
    std::vector<std::size_t> hits;
    if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane &&
        board.rules.layers[item.first].carries(net) &&
        board.rules.layers[item.first].holds(net, end, item.shape.radius, world.plane(item.first)))
        hits.push_back(invalid_cleanup_id);
    const Shape tip = disc(end, 0);
    const Shape line_tip = disc(end, 1);
    for (const std::size_t other_id : neighbors) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other)) continue;
        if (other.first > item.first || item.first > other.last) continue;
        if (other.kind == ItemKind::track && other.shape.count >= 2) {
            if (touching(line_tip, capsule(other.shape.core[0], other.shape.core[1], 0))) hits.push_back(other_id);
        } else if (other.kind == ItemKind::via) {
            if (end == other.shape.core[0] || (total_compat == 1 && touching(tip, other.shape))) hits.push_back(other_id);
        } else if (touching(tip, other.shape)) {
            hits.push_back(other_id);
        }
    }
    return hits;
}

struct TrackJunctionRange {
    double min_t = 1.0;
    double max_t = 0.0;
    bool has_junction = false;
    std::vector<double> pad_via_ts;

    void record(double t) {
        t = std::clamp(t, 0.0, 1.0);
        if (!has_junction) {
            min_t = max_t = t;
            has_junction = true;
        } else {
            min_t = std::min(min_t, t);
            max_t = std::max(max_t, t);
        }
    }
};

static TrackJunctionRange collect_track_junctions(const World& world, const Board& board, int net,
                                                  std::size_t id, const Item& item,
                                                  const std::vector<std::size_t>& neighbors,
                                                  bool a0, bool a1) {
    TrackJunctionRange range;
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const double dx = static_cast<double>(p1.x - p0.x), dy = static_cast<double>(p1.y - p0.y);
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0) return range;
    const auto project_t = [&](Point pt) {
        return (static_cast<double>(pt.x - p0.x) * dx + static_cast<double>(pt.y - p0.y) * dy) / len2;
    };
    if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane &&
        board.rules.layers[item.first].carries(net)) {
        if (board.rules.layers[item.first].holds(net, p0, item.shape.radius, world.plane(item.first))) range.record(0.0);
        if (board.rules.layers[item.first].holds(net, p1, item.shape.radius, world.plane(item.first))) range.record(1.0);
    }
    if (a0) range.record(0.0);
    if (a1) range.record(1.0);
    const __int128 rx = static_cast<__int128>(p1.x) - p0.x;
    const __int128 ry = static_cast<__int128>(p1.y) - p0.y;
    for (const std::size_t other_id : neighbors) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other) ||
            other.first > item.first || item.first > other.last)
            continue;
        if (other.kind == ItemKind::track && other.shape.count >= 2) {
            const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
            for (std::size_t c = 0; c < 2; ++c) {
                if (touching(disc(other.shape.core[c], other.shape.radius), item.shape))
                    range.record(project_t(other.shape.core[c]));
            }
            const __int128 sx = static_cast<__int128>(q1.x) - q0.x;
            const __int128 sy = static_cast<__int128>(q1.y) - q0.y;
            const __int128 qpx = static_cast<__int128>(q0.x) - p0.x;
            const __int128 qpy = static_cast<__int128>(q0.y) - p0.y;
            const __int128 denom = rx * sy - ry * sx;
            const __int128 num_t = qpx * sy - qpy * sx;
            const __int128 num_u = qpx * ry - qpy * rx;
            if (denom != 0) {
                const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
                const bool t_ok = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
                if (u_ok && t_ok) range.record(static_cast<double>(num_t) / static_cast<double>(denom));
            } else if (num_u == 0) {
                const double t0 = project_t(q0), t1 = project_t(q1);
                if (std::max(t0, t1) >= 0.0 && std::min(t0, t1) <= 1.0) {
                    range.record(t0);
                    range.record(t1);
                }
            }
        } else {
            const double t_pv = std::clamp(project_t(centre_of(other)), 0.0, 1.0);
            range.record(t_pv);
            if (t_pv > 0.0 && t_pv < 1.0) range.pad_via_ts.push_back(t_pv);
        }
    }
    return range;
}

static std::vector<std::pair<Point, Point>> build_track_trim_tries(
    const World& world, const Board& board, int net, std::size_t id, const Item& item,
    const std::vector<std::size_t>& neighbors, bool a0, bool a1) {
    TrackJunctionRange range = collect_track_junctions(world, board, net, id, item, neighbors, a0, a1);
    if (!range.has_junction) return {};
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const double dx = static_cast<double>(p1.x - p0.x), dy = static_cast<double>(p1.y - p0.y);
    const double t_lo = a0 ? 0.0 : range.min_t;
    const double t_hi = a1 ? 1.0 : range.max_t;
    if (range.pad_via_ts.empty() && (t_lo >= t_hi || (t_lo <= 0.0 && t_hi >= 1.0))) return {};
    const auto cut_pt = [&](double t) {
        return Point{p0.x + static_cast<Nm>(std::llround(t * dx)), p0.y + static_cast<Nm>(std::llround(t * dy))};
    };
    std::vector<std::pair<Point, Point>> trim_tries;
    if (t_lo < t_hi && !(t_lo <= 0.0 && t_hi >= 1.0)) {
        const Point cut0 = t_lo <= 0.0 ? p0 : cut_pt(t_lo);
        const Point cut1 = t_hi >= 1.0 ? p1 : cut_pt(t_hi);
        trim_tries.emplace_back(cut0, cut1);
        if (t_lo > 0.0 && t_hi < 1.0) {
            trim_tries.emplace_back(cut0, p1);
            trim_tries.emplace_back(p0, cut1);
        }
    }
    std::sort(range.pad_via_ts.begin(), range.pad_via_ts.end());
    const auto add_trim = [&](const std::pair<Point, Point>& cand) {
        if (std::find(trim_tries.begin(), trim_tries.end(), cand) == trim_tries.end()) trim_tries.push_back(cand);
    };
    if (!a1) {
        for (const double t : range.pad_via_ts) add_trim({p0, cut_pt(t)});
    }
    if (!a0) {
        for (auto it = range.pad_via_ts.rbegin(); it != range.pad_via_ts.rend(); ++it) add_trim({cut_pt(*it), p1});
    }
    return trim_tries;
}

static bool try_trim_dangling_track(CleanupSession& session, std::size_t id, std::size_t idx,
                                    const Item& item, const std::vector<std::size_t>& neighbors,
                                    bool a0, bool a1, bool is_coupled_item) {
    World& world = session.world;
    const Board& board = session.board;
    const double old_len = length_of(item.shape.core[0], item.shape.core[1]);
    for (const auto& [ca, cb] : build_track_trim_tries(world, board, session.net, id, item, neighbors, a0, a1)) {
        if (ca == cb || old_len - length_of(ca, cb) < constants::sub_micron_seg_limit.value) continue;
        const Item trimmed = make_track_seg(item, ca, cb, item.shape.radius);
        if (!within(trimmed.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, trimmed))
            continue;
        const std::size_t trim_mark = world.mark();
        world.remove(id);
        if (!world.conflict(trimmed)) {
            const std::size_t next_id = world.add(trimmed);
            if (session.audit.net_sound_for({id, next_id})) {
                session.audit.inherit_terms(id, {next_id});
                if (is_coupled_item) {
                    session.audit.coupled_ids.erase(id);
                    session.audit.coupled_ids.insert(next_id);
                }
                session.replaced[id] = {next_id};
                session.audit.owned[idx] = next_id;
                ++session.changes;
                session.state_changed = true;
                return true;
            }
        }
        world.rollback(trim_mark);
    }
    return false;
}

static bool prune_dangling_track(CleanupSession& session, std::size_t id, std::size_t idx,
                                 const Item& item, bool is_coupled_item) {
    World& world = session.world;
    const Board& board = session.board;
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const std::vector<std::size_t> neighbors = world.meeting(item);
    if (!is_coupled_item && is_stacked_duplicate_track(world, session.net, id, item, neighbors)) {
        const std::size_t mark = world.mark();
        world.remove(id);
        if (session.audit.net_sound_for({id})) {
            session.record_gone(id, idx);
            ++session.changes;
            session.state_changed = true;
            return true;
        }
        world.rollback(mark);
    }
    std::size_t total_compat = 0;
    for (const std::size_t other_id : neighbors) {
        if (other_id == id) continue;
        const Item& other = world.item(other_id);
        if (other.net == session.net && other.kind != ItemKind::keepout &&
            NetAudit::compatible(item, other) && other.first <= item.first && item.first <= other.last)
            ++total_compat;
    }
    const auto has_unique = [](const std::vector<std::size_t>& mine, const std::vector<std::size_t>& theirs) {
        return std::any_of(mine.begin(), mine.end(), [&](std::size_t x) {
            return std::find(theirs.begin(), theirs.end(), x) == theirs.end();
        });
    };
    const std::vector<std::size_t> a0_set = track_end_anchors(world, board, session.net, id, item, p0, neighbors, total_compat);
    const std::vector<std::size_t> a1_set = track_end_anchors(world, board, session.net, id, item, p1, neighbors, total_compat);
    const bool a0 = has_unique(a0_set, a1_set), a1 = has_unique(a1_set, a0_set);
    if (a0 && a1) return false;
    if (is_coupled_item && !a0_set.empty() && !a1_set.empty()) return false;
    const std::size_t mark = world.mark();
    world.remove(id);
    if (session.audit.net_sound_for({id})) {
        session.record_gone(id, idx, true);
        ++session.changes;
        session.state_changed = true;
        return true;
    }
    world.rollback(mark);
    return try_trim_dangling_track(session, id, idx, item, neighbors, a0, a1, is_coupled_item);
}

static void run_prune_dangling_for_net(CleanupSession& session) {
    const World& world = session.world;
    for (bool again = true; again;) {
        again = false;
        const std::size_t owned_limit = session.audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = session.audit.owned[idx];
            if (id == invalid_cleanup_id || !world.present(id)) continue;
            const bool is_coupled_item = session.audit.coupled_ids.count(id) != 0;
            const Item item = world.item(id);
            if (item.kind == ItemKind::via) {
                if (prune_dangling_via(session, id, idx, item, is_coupled_item)) again = true;
            } else if (item.kind == ItemKind::track && item.shape.count >= 2) {
                if (prune_dangling_track(session, id, idx, item, is_coupled_item)) again = true;
            }
        }
    }
}

std::size_t prune_dangling(World& world, std::vector<State>& states,
                           const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_prune_dangling_for_net);
}

}
