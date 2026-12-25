#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

namespace {

struct WeldCand {
    Point target{};
    double dist = 0.0;
    bool is_vertex = false;
};

}

static bool is_unanchored_deg1(const World& world, const Board& board, int net, Point pt,
                               std::size_t self_id, std::size_t layer, const Item& ref_item) {
    const double split_gap = constants::min_split_gap.value;
    if (!ref_item.sense && board.rules.layers[layer].kind == LayerKind::plane &&
        board.rules.layers[layer].carries(net) &&
        board.rules.layers[layer].holds(net, pt, ref_item.shape.radius, world.plane(layer)))
        return false;
    const Item probe{ItemKind::track, net, layer, layer, disc(pt, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t qid : world.meeting(probe)) {
        if (qid == self_id || !world.present(qid)) continue;
        const Item& q = world.item(qid);
        if (q.net != net || q.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, q) ||
            q.first > layer || layer > q.last)
            continue;
        if ((q.kind == ItemKind::pad || q.kind == ItemKind::via) && touching(disc(pt, 0), q.shape)) return false;
        if (is_compat_track(q, net, layer, ref_item)) {
            const Point q0 = q.shape.core[0], q1 = q.shape.core[1];
            if (q0 == pt || q1 == pt) return false;
            if (segment_distance(pt, q0, q1) == 0.0 &&
                length_of(pt, q0) >= split_gap && length_of(pt, q1) >= split_gap)
                return false;
        }
    }
    return true;
}

static bool commit_weld_segs(CleanupSession& session, std::size_t id, const Item& item,
                             bool replace_self, const std::vector<std::pair<Point, Point>>& segs) {
    CommitTrackOpts opts;
    opts.replace_self = replace_self;
    opts.inherit_coupled = true;
    return commit_track_segs(session, id, item, segs, item.shape.radius, opts);
}

static std::vector<WeldCand> gather_weld_cands(const World& world, int net, std::size_t id,
                                               const Item& item, Point end_pt, Nm weld_tol) {
    const double split_gap = constants::min_split_gap.value;
    std::vector<WeldCand> cands;
    const Item weld_probe{ItemKind::track, net, item.first, item.first,
                          disc(end_pt, weld_tol), 0, item.owner, 0, item.sense, 0};
    for (const std::size_t oid : world.meeting(weld_probe)) {
        if (oid == id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, item.first, item)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        const bool on_interior = segment_distance(end_pt, q0, q1) == 0.0;
        const Point proj = project_along_leg(q0, q1, end_pt, false);
        const double dp = length_of(end_pt, proj);
        bool added_q0 = false, added_q1 = false;
        for (std::size_t qi = 0; qi < 2; ++qi) {
            const Point q = qi == 0 ? q0 : q1;
            const double d = length_of(end_pt, q);
            if (d > 0.0 && (d <= static_cast<double>(weld_tol) || ((on_interior || dp <= 1.0) && d < split_gap))) {
                cands.push_back({q, d, true});
                if (qi == 0) added_q0 = true;
                else added_q1 = true;
            }
        }
        if (dp > 0.0 && dp <= static_cast<double>(weld_tol)) {
            const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
            if (d0 <= static_cast<double>(weld_tol)) {
                if (!added_q0 && q0 != end_pt) cands.push_back({q0, length_of(end_pt, q0), true});
            } else if (d1 <= static_cast<double>(weld_tol)) {
                if (!added_q1 && q1 != end_pt) cands.push_back({q1, length_of(end_pt, q1), true});
            } else if (dp > 1.0 || (d0 >= split_gap && d1 >= split_gap)) {
                cands.push_back({proj, dp, false});
            }
        }
    }
    std::sort(cands.begin(), cands.end(), [](const WeldCand& a, const WeldCand& b) {
        if (a.is_vertex != b.is_vertex) return a.is_vertex;
        return a.dist < b.dist;
    });
    return cands;
}

static bool try_weld_acute_bypass(CleanupSession& session, std::size_t id, const Item& item,
                                  Point end_pt, Point other_pt, Point target, bool is_coupled) {
    const World& world = session.world;
    const Item v_probe{ItemKind::track, session.net, item.first, item.first,
                       disc(target, 0), 0, item.owner, 0, item.sense, 0};
    for (const std::size_t oid : world.meeting(v_probe)) {
        if (oid == id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, session.net, item.first, item)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (q0 != target && q1 != target) continue;
        const Point q_other = q0 == target ? q1 : q0;
        if (cross128(target, other_pt, q_other) == 0 || dot128(target, other_pt, target, q_other) <= 0) continue;
        if (q_other == other_pt || dot128(q_other, other_pt, q_other, target) > 0) continue;
        if ((!is_coupled || cross128(other_pt, end_pt, q_other) == 0) &&
            no_acute_at(world, session.net, other_pt, q_other, item.first, item, id, invalid_cleanup_id, true) &&
            no_acute_at(world, session.net, q_other, other_pt, item.first, item, id, invalid_cleanup_id, true) &&
            commit_weld_segs(session, id, item, true, {{other_pt, q_other}}))
            return true;
    }
    return false;
}

static bool try_micro_weld_end(CleanupSession& session, std::size_t id, std::size_t idx, const Item& item,
                               Point end_pt, Point other_pt, bool is_coupled) {
    World& world = session.world;
    const Nm weld_tol = static_cast<Nm>(micro_weld_tol.value);
    const std::vector<WeldCand> cands = gather_weld_cands(world, session.net, id, item, end_pt, weld_tol);
    for (const WeldCand& wc : cands) {
        if (other_pt == wc.target) {
            if (!is_coupled) {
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
            continue;
        }
        const bool ok_other = no_acute_at(world, session.net, other_pt, wc.target, item.first, item, id, invalid_cleanup_id, true);
        const bool ok_target = no_acute_at(world, session.net, wc.target, other_pt, item.first, item, id, invalid_cleanup_id, true);
        if ((!is_coupled || cross128(other_pt, end_pt, wc.target) == 0) &&
            ok_other && ok_target &&
            commit_weld_segs(session, id, item, true, {{other_pt, wc.target}}))
            return true;
        if (!ok_target && try_weld_acute_bypass(session, id, item, end_pt, other_pt, wc.target, is_coupled))
            return true;
        if (dot128(other_pt, end_pt, end_pt, wc.target) >= 0 &&
            no_acute_at(world, session.net, wc.target, end_pt, item.first, item, id, invalid_cleanup_id, true) &&
            commit_weld_segs(session, id, item, false, {{end_pt, wc.target}}))
            return true;
    }
    return false;
}

static std::vector<Point> build_pad_targets(const Item& pad, Point end_pt, Nm inset_margin) {
    const Point pad_c = centre_of(pad);
    const Box pb = pad.shape.bound();
    const Nm half_x = std::max<Nm>(1, (pb.x1 - pb.x0) / 2);
    const Nm half_y = std::max<Nm>(1, (pb.y1 - pb.y0) / 2);
    const Nm inset_x = std::min(half_x, inset_margin);
    const Nm inset_y = std::min(half_y, inset_margin);
    const Point clamped{std::clamp(end_pt.x, pb.x0 + inset_x, pb.x1 - inset_x),
                        std::clamp(end_pt.y, pb.y0 + inset_y, pb.y1 - inset_y)};
    std::vector<Point> targets;
    const auto add_target = [&](Point pt) {
        if (!touching(disc(pt, 0), pad.shape)) return;
        if (std::find(targets.begin(), targets.end(), pt) == targets.end()) targets.push_back(pt);
    };
    add_target(pad_c);
    add_target(clamped);
    const double d_c = length_of(end_pt, pad_c);
    if (d_c > 0.0) {
        double lo = 0.0, hi = 1.0;
        while ((hi - lo) * d_c > 1.0) {
            const double mid = (lo + hi) / 2.0;
            if (mid <= lo || mid >= hi) break;
            const Point probe_pt{end_pt.x + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.x - end_pt.x))),
                                 end_pt.y + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.y - end_pt.y)))};
            if (touching(disc(probe_pt, 0), pad.shape)) hi = mid;
            else lo = mid;
        }
        const double step_in = std::min(static_cast<double>(std::min(half_x, half_y)), static_cast<double>(inset_margin));
        const double t_in = std::min(1.0, hi + step_in / d_c);
        const Point ray_inset{end_pt.x + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.x - end_pt.x))),
                              end_pt.y + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.y - end_pt.y)))};
        add_target(ray_inset);
    }
    return targets;
}

static bool try_snap_to_pad_target(CleanupSession& session, std::size_t id, const Item& item,
                                   Point end_pt, Point other_pt, Point target, bool is_coupled) {
    const World& world = session.world;
    if (other_pt != target && cross128(other_pt, end_pt, target) == 0 &&
        dot128(other_pt, end_pt, other_pt, target) > 0 &&
        segs_non_acute_and_clear(world, session.net, {{other_pt, target}}, item.first, item, id, false) &&
        commit_weld_segs(session, id, item, true, {{other_pt, target}}))
        return true;
    for (const std::vector<Point>& pts : octilinear_paths(end_pt, target)) {
        if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
        std::vector<std::pair<Point, Point>> segs;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (segs_non_acute_and_clear(world, session.net, segs, item.first, item, id, false) &&
            commit_weld_segs(session, id, item, false, segs))
            return true;
    }
    if (dot128(other_pt, end_pt, end_pt, target) >= 0 &&
        segs_non_acute_and_clear(world, session.net, {{end_pt, target}}, item.first, item, id, false) &&
        commit_weld_segs(session, id, item, false, {{end_pt, target}}))
        return true;
    if (!is_coupled && other_pt != target && dot128(other_pt, end_pt, other_pt, target) > 0 &&
        segs_non_acute_and_clear(world, session.net, {{other_pt, target}}, item.first, item, id, false) &&
        commit_weld_segs(session, id, item, true, {{other_pt, target}}))
        return true;
    if (!is_coupled && dot128(other_pt, end_pt, end_pt, target) < 0) {
        if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, target)) {
            if (dot128(other_pt, *proj, *proj, target) >= 0 &&
                segs_non_acute_and_clear(world, session.net, {{other_pt, *proj}, {*proj, target}},
                                         item.first, item, id, false) &&
                commit_weld_segs(session, id, item, true, {{other_pt, *proj}, {*proj, target}}))
                return true;
        }
    }
    return false;
}

static bool try_pad_graze_end(CleanupSession& session, std::size_t id, const Item& item,
                              Point end_pt, Point other_pt, bool is_coupled) {
    const World& world = session.world;
    const Nm graze_tol = std::max(static_cast<Nm>(pad_graze_snap_tol.value), item.shape.radius);
    const Nm inset_margin = static_cast<Nm>(pad_interior_inset.value);
    const Item pad_probe{ItemKind::track, session.net, item.first, item.first,
                         disc(end_pt, graze_tol), 0, item.owner, 0, item.sense, 0};
    std::vector<std::pair<std::size_t, double>> pad_cands;
    for (const std::size_t pid : world.meeting(pad_probe)) {
        if (!world.present(pid)) continue;
        const Item& p = world.item(pid);
        if (p.kind != ItemKind::pad || p.net != session.net || p.first > item.first || item.first > p.last) continue;
        if (!touching(disc(end_pt, graze_tol), p.shape)) continue;
        pad_cands.emplace_back(pid, length_of(end_pt, centre_of(p)));
    }
    std::sort(pad_cands.begin(), pad_cands.end(),
              [](const std::pair<std::size_t, double>& a, const std::pair<std::size_t, double>& b) {
                  return a.second < b.second;
              });
    for (const auto& [pid, dist] : pad_cands) {
        (void)dist;
        for (const Point target : build_pad_targets(world.item(pid), end_pt, inset_margin)) {
            if (try_snap_to_pad_target(session, id, item, end_pt, other_pt, target, is_coupled)) return true;
        }
    }
    return false;
}

static void run_weld_for_net(CleanupSession& session) {
    const World& world = session.world;
    const std::size_t owned_limit = session.audit.owned.size();
    for (std::size_t idx = 0; idx < owned_limit; ++idx) {
        const std::size_t id = session.audit.owned[idx];
        if (id == invalid_cleanup_id || !world.present(id)) continue;
        const Item item = world.item(id);
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        if (p0 == p1) continue;
        const bool is_coupled = session.audit.coupled_ids.count(id) != 0;
        for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
            if (!world.present(id)) break;
            const Point end_pt = end_idx == 0 ? p0 : p1;
            const Point other_pt = end_idx == 0 ? p1 : p0;
            if (!is_unanchored_deg1(world, session.board, session.net, end_pt, id, item.first, item)) continue;
            if (try_micro_weld_end(session, id, idx, item, end_pt, other_pt, is_coupled)) {
                if (!world.present(id)) break;
                continue;
            }
            if (try_pad_graze_end(session, id, item, end_pt, other_pt, is_coupled)) {
                if (!world.present(id)) break;
                continue;
            }
            if (try_kiss_weld_end(session, id, idx, item, end_pt, other_pt, is_coupled)) {
                if (!world.present(id)) break;
            }
        }
    }
    straighten_hairpin_vertices(session);
}

std::size_t weld_micro_stubs_and_pad_grazes(World& world, std::vector<State>& states,
                                            const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_weld_for_net);
}

}
