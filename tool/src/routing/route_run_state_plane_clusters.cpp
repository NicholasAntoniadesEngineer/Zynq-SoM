#include "route_run_state_internal.hpp"

#include <algorithm>
#include <limits>
#include <set>

namespace schgen::route::run_detail {

namespace {

struct DirectPairChoice {
    bool found = false;
    Point pt_u{};
    Point pt_v{};
    const Item* best_up = nullptr;
    const Item* best_vp = nullptr;
};

struct JoinedClusterMember {
    std::size_t term = 0;
    std::vector<std::size_t> ids;
    double length = 0.0;
};

Nm pad_min_dim_on_face(const World& world, const std::vector<std::size_t>& items, std::size_t face, const Item* fallback) {
    Nm best = 0;
    for (const std::size_t id : items) {
        const Item& it = world.item(id);
        if (it.kind != ItemKind::pad || it.first > face || face > it.last) continue;
        const Box b = it.shape.bound();
        const Nm d = std::min(b.x1 - b.x0, b.y1 - b.y0);
        best = best == 0 ? d : std::max(best, d);
    }
    if (best == 0 && fallback != nullptr) {
        const Box b = fallback->shape.bound();
        best = std::min(b.x1 - b.x0, b.y1 - b.y0);
    }
    return best;
}

DirectPairChoice best_direct_link_pair(const World& world, const std::vector<std::size_t>& u_items,
                                       const std::vector<std::size_t>& v_items, std::size_t face, bool clamp_v) {
    DirectPairChoice best;
    double best_pair = std::numeric_limits<double>::max();
    double best_v_area = 0.0;
    double best_u_area = 0.0;
    double best_dist = std::numeric_limits<double>::max();
    for (const std::size_t uid : u_items) {
        const Item& up = world.item(uid);
        if (up.first > face || face > up.last) continue;
        const Point cu = centre_of(up);
        const Box bu = up.shape.bound();
        const double area_u = box_area(bu);
        for (const std::size_t vid : v_items) {
            const Item& vp = world.item(vid);
            if (vp.first > face || face > vp.last) continue;
            const Point cv = centre_of(vp);
            const Box bv = vp.shape.bound();
            const double area_v = box_area(bv);
            const double d = length_of(cu, cv);
            const double g = clamp_v ? box_gap(bu, bv) : d;
            const bool better = !best.found || g < best_pair ||
                                (g == best_pair && (area_v > best_v_area ||
                                                    (area_v == best_v_area && (area_u > best_u_area ||
                                                                               (area_u == best_u_area && d < best_dist)))));
            if (better) {
                best_pair = g;
                best_v_area = area_v;
                best_u_area = area_u;
                best_dist = d;
                best.pt_u = cu;
                best.pt_v = cv;
                best.best_up = &up;
                best.best_vp = &vp;
                best.found = true;
            }
        }
    }
    return best;
}

std::vector<Nm> build_direct_link_widths(const World& world, int net, const std::vector<std::size_t>& u_items,
                                         const std::vector<std::size_t>& v_items, std::size_t face,
                                         const SearchSetup& base_s, const DirectPairChoice& pair, Nm min_width_floor) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm u_pad_w = pad_min_dim_on_face(world, u_items, face, pair.best_up);
    const Nm v_pad_w = pad_min_dim_on_face(world, v_items, face, pair.best_vp);
    const Nm min_pad_w = (u_pad_w > 0 && v_pad_w > 0) ? std::min(u_pad_w, v_pad_w) : std::max(u_pad_w, v_pad_w);
    const bool inner = face > 0 && face + 1 < board.rules.layers.size();
    const Nm carry_w = base_s.amps > 0.0 ? width_for(base_s.amps, board.rules.layers[face].copper, inner) : Nm{0};
    const Nm full_w = std::max({entry.track, net_entry.min_track, base_s.min_track, carry_w});
    const Nm base_w = std::max({board.rules.least_track, entry.track, net_entry.min_track});
    const Nm neck_w = std::max({board.rules.least_track, net_entry.min_track, stub_floor_width(board, entry)});
    const Nm pad_fit_w = min_pad_w > 0 ? std::clamp(min_pad_w, std::min(neck_w, base_w), std::max(neck_w, base_w)) : base_w;
    std::vector<Nm> widths{full_w};
    if (!base_s.narrowest && base_w < full_w) widths.push_back(base_w);
    if (pad_fit_w < widths.back() && pad_fit_w > neck_w) widths.push_back(pad_fit_w);
    if (neck_w < widths.back()) widths.push_back(neck_w);
    if (min_width_floor > 0) {
        widths.erase(std::remove_if(widths.begin(), widths.end(), [&](Nm w) { return w < min_width_floor; }), widths.end());
    }
    return widths;
}

bool no_acute_at_pt(const World& world, int net, std::size_t face, const Item* best_vp, Point vertex, Point next_pt) {
    if (vertex == next_pt) return true;
    const Item probe{ItemKind::track, net, face, face, disc(vertex, 0), 0, {}, 0};
    for (const std::size_t oid : world.meeting(probe)) {
        const Item& o = world.item(oid);
        if (o.kind != ItemKind::track || o.net != net || o.first != face || o.sense || o.shape.count < 2) continue;
        if (o.owner == planned_drop && best_vp != nullptr && touching(disc(vertex, 0), best_vp->shape)) continue;
        const Point q0 = o.shape.core[0];
        const Point q1 = o.shape.core[1];
        if (q0 == q1) continue;
        if (q0 == vertex || q1 == vertex) {
            const Point q_other = q0 == vertex ? q1 : q0;
            if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
        }
    }
    return true;
}

bool clean_direct_interior(const World& world, int net, std::size_t face, const Item* best_vp,
                           const Item& seg, Point p0, Point p1) {
    for (const std::size_t oid : world.meeting(seg)) {
        const Item& o = world.item(oid);
        if (o.kind != ItemKind::track || o.net != net || o.first != face || o.sense || o.shape.count < 2) continue;
        if (o.owner == planned_drop) continue;
        if (best_vp != nullptr && touching(disc(p1, 0), best_vp->shape) && touching(o.shape, best_vp->shape)) continue;
        const Point q0 = o.shape.core[0];
        const Point q1 = o.shape.core[1];
        if (q0 != p0 && q1 != p0 && q0 != p1 && q1 != p1) return false;
    }
    return true;
}

bool try_lay_direct_pts(World& world, int net, std::size_t face, const Item* best_vp,
                        const std::vector<Point>& pts, Nm rad, std::vector<std::size_t>& out_ids, double& out_len) {
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
        if (!no_acute_at_pt(world, net, face, best_vp, pts[k], pts[k + 1]) ||
            !no_acute_at_pt(world, net, face, best_vp, pts[k + 1], pts[k])) {
            return false;
        }
    }
    const Board& board = world.board();
    const std::size_t mark = world.mark();
    out_ids.clear();
    double len = 0.0;
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
        if (pts[k] == pts[k + 1]) continue;
        const Item seg{ItemKind::track, net, face, face, capsule(pts[k], pts[k + 1], rad), 0, {}, 0};
        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) ||
            track_crosses_split(board, seg) || !clean_direct_interior(world, net, face, best_vp, seg, pts[k], pts[k + 1])) {
            world.rollback(mark);
            out_ids.clear();
            return false;
        }
        out_ids.push_back(world.add(seg));
        len += length_of(pts[k], pts[k + 1]);
    }
    if (out_ids.empty()) {
        world.rollback(mark);
        return false;
    }
    out_len = len;
    return true;
}

std::vector<char> collect_local_shunt_caps(const PlaneCtx& ctx, const CompPadsMap& comp_pads) {
    std::vector<char> is_shunt_cap(ctx.job.terminals.size(), 0);
    for (std::size_t t = 0; t < ctx.job.terminals.size(); ++t) {
        if (ctx.state.done[t] || (!ctx.state.taps.empty() && !ctx.state.taps[t].empty()) ||
            ctx.job.terminals[t].items.size() != 1) continue;
        const Item& pad = ctx.board.fixed[ctx.job.terminals[t].items.front()];
        if (pad.kind != ItemKind::pad || pad.first != pad.last || pad.owner.empty()) continue;
        const std::size_t dot = pad.owner.find('.');
        if (dot == std::string::npos || dot == 0) continue;
        const auto pit = comp_pads.find(pad.owner.substr(0, dot));
        if (pit == comp_pads.end() || pit->second.size() != 2) continue;
        std::size_t own_count = 0;
        std::size_t ref_count = 0;
        for (const Item* other : pit->second) {
            if (other->net == ctx.job.net) ++own_count;
            else if (ctx.board.references.count(other->net) != 0) ++ref_count;
        }
        if (own_count == 1 && ref_count == 1) is_shunt_cap[t] = 1;
    }
    return is_shunt_cap;
}

void grow_local_power_cluster(const PlaneCtx& ctx, std::size_t a, std::size_t face_a, const std::string& seed_part,
                              const std::vector<char>& is_shunt_cap, std::vector<std::size_t>& siblings,
                              std::vector<std::size_t>& caps, std::vector<std::size_t>& members) {
    const double reach = constants::power_cap_bridge_reach.value;
    const double cluster_span = constants::power_cap_cluster_span.value;
    std::set<std::size_t> in_cluster{a};
    if (!seed_part.empty()) {
        for (std::size_t b = 0; b < ctx.job.terminals.size(); ++b) {
            if (b == a || ctx.state.done[b] || is_shunt_cap[b] ||
                (!ctx.state.taps.empty() && !ctx.state.taps[b].empty())) continue;
            const Item& pad_b = ctx.board.fixed[ctx.job.terminals[b].items.front()];
            if (pad_b.first != face_a || pad_b.last != face_a || part_prefix(pad_b.owner) != seed_part) continue;
            if (length_of(ctx.job.terminals[a].centre, ctx.job.terminals[b].centre) > reach) continue;
            siblings.push_back(b);
            members.push_back(b);
            in_cluster.insert(b);
        }
    }
    bool grew = true;
    while (grew) {
        grew = false;
        for (std::size_t b = 0; b < ctx.job.terminals.size(); ++b) {
            if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || ctx.state.done[b]) continue;
            const Item& pad_b = ctx.board.fixed[ctx.job.terminals[b].items.front()];
            if (pad_b.first != face_a || pad_b.last != face_a) continue;
            if (length_of(ctx.job.terminals[a].centre, ctx.job.terminals[b].centre) > cluster_span) continue;
            const bool near_member = std::any_of(members.begin(), members.end(), [&](std::size_t m) {
                return length_of(ctx.job.terminals[m].centre, ctx.job.terminals[b].centre) <= reach;
            });
            if (!near_member) continue;
            in_cluster.insert(b);
            members.push_back(b);
            caps.push_back(b);
            grew = true;
        }
    }
}

void try_link_local_member(PlaneCtx& ctx, std::size_t a, std::size_t u, std::size_t best_v, std::size_t face_a,
                           const std::vector<std::size_t>& targets, const SearchSetup& link_s,
                           std::vector<std::size_t>& joined_terms, std::vector<std::size_t>& bridge_ids,
                           std::vector<JoinedClusterMember>& joined_links) {
    const double reach = constants::power_cap_bridge_reach.value;
    const std::size_t u_mark = ctx.world.mark();
    std::vector<std::size_t> u_ids;
    double u_len = 0.0;
    for (const std::size_t v : targets) {
        if (v != best_v && length_of(ctx.job.terminals[u].centre, ctx.job.terminals[v].centre) > reach) break;
        if (try_bridge_surface_or_direct(ctx.world, ctx.job.net, ctx.opened,
                                         ctx.job.terminals[u].items, ctx.job.terminals[v].items,
                                         terminal_with_stubs(ctx.state, u), terminal_with_stubs(ctx.state, v),
                                         ctx.job.terminals[u].centre, ctx.job.terminals[v].centre,
                                         face_a, link_s, false, 0, u_ids, u_len)) {
            std::vector<std::size_t> check_ids{ctx.job.terminals[a].items.front(), ctx.job.terminals[u].items.front()};
            check_ids.insert(check_ids.end(), u_ids.begin(), u_ids.end());
            if (items_one_component(ctx.world, ctx.job.net, check_ids)) {
                joined_terms.push_back(u);
                bridge_ids.insert(bridge_ids.end(), u_ids.begin(), u_ids.end());
                joined_links.push_back({u, std::move(u_ids), u_len});
                return;
            }
        }
        ctx.world.rollback(u_mark);
        u_ids.clear();
    }
    ctx.world.rollback(u_mark);
}

void connect_local_cluster_pool(PlaneCtx& ctx, std::size_t a, std::size_t face_a, double seed_amps, double est_amps,
                                const SearchSetup& base_drop, std::vector<std::size_t> pool, bool is_sibling_pool,
                                std::vector<std::size_t>& joined_terms, std::vector<std::size_t>& bridge_ids,
                                std::vector<JoinedClusterMember>& joined_links) {
    while (!pool.empty()) {
        std::size_t best_idx = pool.size();
        std::size_t best_v = a;
        double best_d = std::numeric_limits<double>::max();
        for (std::size_t idx = 0; idx < pool.size(); ++idx) {
            const std::size_t u = pool[idx];
            for (const std::size_t v : joined_terms) {
                const double d = length_of(ctx.job.terminals[u].centre, ctx.job.terminals[v].centre);
                if (d < best_d) {
                    best_d = d;
                    best_idx = idx;
                    best_v = v;
                }
            }
        }
        if (best_idx == pool.size()) break;
        const std::size_t u = pool[best_idx];
        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
        std::vector<std::size_t> targets = joined_terms;
        std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
            return length_of(ctx.job.terminals[u].centre, ctx.job.terminals[lhs].centre) <
                   length_of(ctx.job.terminals[u].centre, ctx.job.terminals[rhs].centre);
        });
        SearchSetup link_s = is_sibling_pool ? base_drop : ctx.setup.search;
        const double amps_u = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[u];
        link_s.amps = is_sibling_pool ? est_amps : std::max(amps_u, std::min(est_amps, seed_amps));
        if (plane_bulk_needs_heavy(ctx, a)) link_s.min_track = std::max(link_s.min_track, ctx.bulk_min_w);
        try_link_local_member(ctx, a, u, best_v, face_a, targets, link_s, joined_terms, bridge_ids, joined_links);
    }
}

void drop_and_commit_local_cluster(PlaneCtx& ctx, std::size_t a, std::size_t face_a, double seed_amps,
                                   const SearchSetup& base_drop, std::size_t cluster_mark,
                                   const std::vector<std::size_t>& joined_terms,
                                   const std::vector<std::size_t>& bridge_ids,
                                   const std::vector<JoinedClusterMember>& joined_links) {
    double joined_amps = 0.0;
    if (!ctx.state.amps.empty()) {
        for (const std::size_t t : joined_terms) joined_amps += ctx.state.amps[t];
    }
    const double effective_amps = std::max(joined_amps, seed_amps);
    const std::size_t req = vias_for(joined_amps, ctx.board.rules.vias[ctx.entry.via].drill);
    const std::size_t min_v = ctx.is_bulk ? ctx.bulk_min_v : std::size_t{2};
    const std::size_t des = (effective_amps >= constants::power_redundant_via_amps.value || plane_bulk_needs_heavy(ctx, a))
                                ? std::max(req, min_v)
                                : req;
    std::vector<std::size_t> drop_sources;
    for (const std::size_t t : joined_terms) {
        const std::vector<std::size_t> t_items = terminal_with_stubs(ctx.state, t);
        drop_sources.insert(drop_sources.end(), t_items.begin(), t_items.end());
    }
    SearchSetup drop_setup = base_drop;
    if (joined_amps > drop_setup.amps) drop_setup.amps = joined_amps;
    DropAttempt drop_res = run_plane_drops_from(ctx, drop_sources, ctx.job.terminals[a].centre, face_a,
                                                joined_amps, req, des, drop_setup, false, false);
    if (!drop_res.ok && !drop_setup.narrowest) {
        drop_res = run_plane_drops_from(ctx, drop_sources, ctx.job.terminals[a].centre, face_a,
                                        joined_amps, req, des, drop_setup, true, false);
    }
    std::vector<std::size_t> all_cluster = bridge_ids;
    all_cluster.insert(all_cluster.end(), drop_res.laid.begin(), drop_res.laid.end());
    std::vector<std::size_t> check_cluster = all_cluster;
    for (const std::size_t t : joined_terms) {
        if (!ctx.job.terminals[t].items.empty()) check_cluster.push_back(ctx.job.terminals[t].items.front());
    }
    const bool sound = drop_res.ok && items_one_component(ctx.world, ctx.job.net, check_cluster) &&
                       ctx.world.pour_holds(ctx.job.net) &&
                       load_of(ctx.world, all_cluster, BranchCluster::finished).sound &&
                       plane_cluster_sound(ctx.world, ctx.job.net, check_cluster, ctx.total_stated);
    if (!sound) {
        ctx.world.rollback(cluster_mark);
        return;
    }
    record_plane_terminal_done(ctx.state, a, drop_res.laid, drop_res.length, drop_res.drilled, false);
    for (const JoinedClusterMember& jm : joined_links) {
        record_plane_terminal_done(ctx.state, jm.term, jm.ids, jm.length, 0, true);
    }
}

void try_seed_local_cluster(PlaneCtx& ctx, std::size_t a, const std::vector<char>& is_shunt_cap) {
    if (ctx.state.done[a] || (!ctx.state.taps.empty() && !ctx.state.taps[a].empty())) return;
    const Nm drill = ctx.board.rules.vias[ctx.entry.via].drill;
    const double seed_amps = plane_part_amps(ctx, a);
    const std::size_t req_a = vias_for(seed_amps, drill);
    if (ctx.multi_via_only && req_a < 2) return;
    if (seed_amps < constants::power_redundant_via_amps.value && !plane_bulk_needs_heavy(ctx, a) && req_a <= 1) return;
    const Item& pad_a = ctx.board.fixed[ctx.job.terminals[a].items.front()];
    if (pad_a.first != pad_a.last || ctx.board.rules.layers[pad_a.first].kind != LayerKind::signal) return;
    const std::size_t face_a = pad_a.first;
    std::vector<std::size_t> siblings, caps, members{a};
    grow_local_power_cluster(ctx, a, face_a, part_prefix(pad_a.owner), is_shunt_cap, siblings, caps, members);
    if (siblings.empty() && caps.empty()) return;
    double est_amps = seed_amps;
    if (!ctx.state.amps.empty()) {
        double sum_amps = 0.0;
        for (const std::size_t m : members) sum_amps += ctx.state.amps[m];
        est_amps = std::max(est_amps, sum_amps);
    }
    const SearchSetup base_drop = sized_plane_drop(ctx, a);
    const std::size_t cluster_mark = ctx.world.mark();
    std::vector<std::size_t> joined_terms{a};
    std::vector<std::size_t> bridge_ids;
    std::vector<JoinedClusterMember> joined_links;
    connect_local_cluster_pool(ctx, a, face_a, seed_amps, est_amps, base_drop, std::move(siblings), true,
                               joined_terms, bridge_ids, joined_links);
    connect_local_cluster_pool(ctx, a, face_a, seed_amps, est_amps, base_drop, std::move(caps), false,
                               joined_terms, bridge_ids, joined_links);
    if (joined_links.empty()) {
        ctx.world.rollback(cluster_mark);
        return;
    }
    drop_and_commit_local_cluster(ctx, a, face_a, seed_amps, base_drop, cluster_mark, joined_terms, bridge_ids, joined_links);
}

}

CompPadsMap build_comp_pads(const Board& board) {
    CompPadsMap comp_pads;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.owner.empty()) continue;
        const std::size_t dot = item.owner.find('.');
        if (dot == std::string::npos || dot == 0) continue;
        comp_pads[item.owner.substr(0, dot)].push_back(&item);
    }
    return comp_pads;
}

double surface_bridge_cap(Point a, Point b) {
    return std::min(static_cast<double>(surface_bridge_max_len.value),
                    surface_bridge_detour_ratio.value * length_of(a, b) +
                        static_cast<double>(surface_bridge_detour_slack.value));
}

bool items_one_component(const World& world, int net, const std::vector<std::size_t>& required_ids) {
    std::vector<std::size_t> seeds;
    for (const std::size_t id : required_ids) {
        if (world.present(id)) seeds.push_back(id);
    }
    if (seeds.size() <= 1) return true;
    std::vector<std::size_t> bfs{seeds.front()};
    std::set<std::size_t> reached{seeds.front()};
    for (std::size_t head = 0; head < bfs.size(); ++head) {
        world.each_meeting(world.item(bfs[head]), [&](std::size_t oid) {
            if (reached.count(oid) != 0) return;
            const Item& other = world.item(oid);
            if (other.net != net || other.kind == ItemKind::keepout || other.sense) return;
            reached.insert(oid);
            bfs.push_back(oid);
        });
    }
    return std::all_of(seeds.begin(), seeds.end(), [&](std::size_t id) { return reached.count(id) != 0; });
}

bool connected_pads_on_layer(const World& world, int net, std::size_t src_id, std::size_t dst_id, std::size_t face) {
    if (src_id == dst_id) return true;
    std::vector<std::size_t> bfs{src_id};
    std::set<std::size_t> seen{src_id};
    for (std::size_t head = 0; head < bfs.size(); ++head) {
        Item probe = world.item(bfs[head]);
        probe.first = face;
        probe.last = face;
        world.each_meeting(probe, [&](std::size_t oid) {
            if (seen.count(oid) != 0) return;
            const Item& other = world.item(oid);
            if (other.net != net || other.kind == ItemKind::keepout || other.sense) return;
            if (other.first > face || face > other.last) return;
            seen.insert(oid);
            bfs.push_back(oid);
        });
        if (seen.count(dst_id) != 0) return true;
    }
    return false;
}

bool route_surface_link(World& world, int net, std::size_t& opened, const std::vector<std::size_t>& src,
                        const std::vector<std::size_t>& dst, const SearchSetup& base_s,
                        std::vector<std::size_t>& out_ids, double& out_len) {
    const Board& board = world.board();
    const auto try_link = [&](bool narrow) {
        SearchSetup s = base_s;
        s.surface = true;
        s.off_plane = true;
        if (narrow) s.narrowest = true;
        const SearchResult found = find_path(world, s, net, src, dst);
        opened += found.opened;
        if (!found.path || found.path->vias > 0) return false;
        const std::size_t mark = world.mark();
        out_ids.clear();
        for (const Item& item : found.path->items) {
            if (item.kind != ItemKind::track || !within(item.shape, board.outline, board.rules.edge_clearance) ||
                world.conflict(item) || track_crosses_split(board, item)) {
                world.rollback(mark);
                out_ids.clear();
                return false;
            }
            out_ids.push_back(world.add(item));
        }
        if (out_ids.empty()) {
            world.rollback(mark);
            return false;
        }
        out_len = found.path->length;
        return true;
    };
    return try_link(false) || (!base_s.narrowest && try_link(true));
}

bool try_direct_link_items(World& world, int net, const std::vector<std::size_t>& u_items,
                           const std::vector<std::size_t>& v_items, std::size_t face,
                           const SearchSetup& base_s, std::vector<std::size_t>& out_ids,
                           double& out_len, bool clamp_v, Nm min_width_floor) {
    const DirectPairChoice pair = best_direct_link_pair(world, u_items, v_items, face, clamp_v);
    if (!pair.found || (!clamp_v && pair.pt_u == pair.pt_v)) return false;
    const std::vector<Nm> widths = build_direct_link_widths(world, net, u_items, v_items, face, base_s, pair, min_width_floor);
    for (const Nm w : widths) {
        const Nm rad = (w + 1) / 2;
        const Point anchor_u = pair.pt_u;
        Point anchor_v = pair.pt_v;
        if (clamp_v && pair.best_vp != nullptr) {
            const Box b = pair.best_vp->shape.bound();
            anchor_v = {b.x1 - b.x0 > 2 * rad ? std::clamp(anchor_u.x, b.x0 + rad, b.x1 - rad) : (b.x0 + b.x1) / 2,
                        b.y1 - b.y0 > 2 * rad ? std::clamp(anchor_u.y, b.y0 + rad, b.y1 - rad) : (b.y0 + b.y1) / 2};
        }
        if (anchor_u == anchor_v) continue;
        for (const std::vector<Point>& pts : octilinear_paths(anchor_u, anchor_v)) {
            if (try_lay_direct_pts(world, net, face, pair.best_vp, pts, rad, out_ids, out_len)) return true;
        }
    }
    return false;
}

bool try_bridge_surface_or_direct(World& world, int net, std::size_t& opened,
                                  const std::vector<std::size_t>& u_direct, const std::vector<std::size_t>& v_direct,
                                  const std::vector<std::size_t>& u_surf, const std::vector<std::size_t>& v_surf,
                                  Point u_pt, Point v_pt, std::size_t face, const SearchSetup& link_s,
                                  bool clamp_v, Nm min_width_floor,
                                  std::vector<std::size_t>& out_ids, double& out_len) {
    if (try_direct_link_items(world, net, u_direct, v_direct, face, link_s, out_ids, out_len, clamp_v, min_width_floor)) {
        return true;
    }
    return route_surface_link(world, net, opened, u_surf, v_surf, link_s, out_ids, out_len) &&
           out_len <= surface_bridge_cap(u_pt, v_pt);
}

void bridge_local_power_clusters(PlaneCtx& ctx) {
    if (ctx.setup.drops_alone || ctx.senses_only || ctx.board.references.count(ctx.job.net) != 0) return;
    const CompPadsMap comp_pads = build_comp_pads(ctx.board);
    const std::vector<char> is_shunt_cap = collect_local_shunt_caps(ctx, comp_pads);
    for (const std::size_t a : ctx.drop_order) try_seed_local_cluster(ctx, a, is_shunt_cap);
}

}
