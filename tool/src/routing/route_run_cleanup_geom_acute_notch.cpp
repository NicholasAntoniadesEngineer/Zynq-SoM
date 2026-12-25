#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

static bool is_axis_seg(Point a, Point b) {
    return a.x == b.x || a.y == b.y;
}

static bool try_notch_axis_projection(CleanupSession& session, std::size_t layer,
                                      std::size_t id_mut, std::size_t id_keep,
                                      const Item& it_mut, const Item& it_keep,
                                      Point v_keep, Point far_keep, Point far_mut, bool keep_mut) {
    const World& world = session.world;
    const double micro_lim = constants::micro_seg_collapse.value;
    const double split_gap = constants::min_split_gap.value;
    const std::optional<Point> proj = project_strict_inside(v_keep, far_keep, far_mut);
    if (!proj) return false;
    const std::size_t ignore2 = keep_mut ? id_keep : invalid_cleanup_id;
    if (*proj == far_mut ||
        length_of(*proj, far_mut) < micro_lim ||
        length_of(*proj, v_keep) < split_gap ||
        length_of(*proj, far_keep) < split_gap)
        return false;
    if (!no_acute_at(world, session.net, far_mut, *proj, layer, it_mut, id_mut, ignore2, false) ||
        !no_near_acute_at(world, session.net, far_mut, *proj, layer, it_mut, id_mut, ignore2) ||
        !no_acute_at(world, session.net, *proj, far_mut, layer, it_mut, id_mut, ignore2, false) ||
        !no_near_acute_at(world, session.net, *proj, far_mut, layer, it_mut, id_mut, ignore2))
        return false;
    if (keep_mut) {
        const std::vector<Item> pieces{
            make_track_seg(it_keep, v_keep, *proj, it_keep.shape.radius),
            make_track_seg(it_keep, *proj, far_keep, it_keep.shape.radius),
            make_track_seg(it_mut, *proj, far_mut, it_mut.shape.radius)
        };
        return pieces_valid_acute(world, session.net, pieces, layer, it_mut, id_mut, id_keep) &&
               commit_replace_acute(session, {id_mut, id_keep}, pieces, false);
    }
    const std::vector<Item> pieces{make_track_seg(it_mut, *proj, far_mut, it_mut.shape.radius)};
    return pieces_valid_acute(world, session.net, pieces, layer, it_mut, id_mut, invalid_cleanup_id) &&
           commit_replace_acute(session, {id_mut}, pieces, false);
}

static bool try_notch_elbow_paths(CleanupSession& session, std::size_t layer,
                                  std::size_t id_mut, const Item& it_mut,
                                  Point start, Point far_mut, Point k) {
    const World& world = session.world;
    std::vector<std::vector<Point>> paths;
    const Nm l1_nm = std::abs(k.x - start.x) + std::abs(k.y - start.y);
    const Nm l2_nm = std::abs(far_mut.x - k.x) + std::abs(far_mut.y - k.y);
    const Nm chamfer = std::min(l1_nm, l2_nm) / static_cast<Nm>(elbow_chamfer_div.value);
    if (chamfer > 0) {
        const Nm sx1 = k.x > start.x ? Nm{1} : (k.x < start.x ? Nm{-1} : Nm{0});
        const Nm sy1 = k.y > start.y ? Nm{1} : (k.y < start.y ? Nm{-1} : Nm{0});
        const Nm sx2 = far_mut.x > k.x ? Nm{1} : (far_mut.x < k.x ? Nm{-1} : Nm{0});
        const Nm sy2 = far_mut.y > k.y ? Nm{1} : (far_mut.y < k.y ? Nm{-1} : Nm{0});
        const Point c1{k.x - sx1 * chamfer, k.y - sy1 * chamfer};
        const Point c2{k.x + sx2 * chamfer, k.y + sy2 * chamfer};
        if (c1 != start && c1 != c2 && c2 != far_mut) paths.push_back({start, c1, c2, far_mut});
    }
    paths.push_back({start, k, far_mut});
    for (const std::vector<Point>& pts : paths) {
        if (pts.size() < 3) continue;
        if (!no_acute_at(world, session.net, start, pts[1], layer, it_mut, id_mut, invalid_cleanup_id, false) ||
            !no_near_acute_at(world, session.net, start, pts[1], layer, it_mut, id_mut, invalid_cleanup_id) ||
            !no_acute_at(world, session.net, far_mut, pts[pts.size() - 2], layer, it_mut, id_mut, invalid_cleanup_id, false) ||
            !no_near_acute_at(world, session.net, far_mut, pts[pts.size() - 2], layer, it_mut, id_mut, invalid_cleanup_id))
            continue;
        bool knees_ok = true;
        for (std::size_t m = 1; m + 1 < pts.size() && knees_ok; ++m) {
            if (dot128(pts[m], pts[m - 1], pts[m], pts[m + 1]) > 0 ||
                !no_acute_at(world, session.net, pts[m], pts[m - 1], layer, it_mut, id_mut, invalid_cleanup_id, false) ||
                !no_acute_at(world, session.net, pts[m], pts[m + 1], layer, it_mut, id_mut, invalid_cleanup_id, false) ||
                !no_near_acute_at(world, session.net, pts[m], pts[m - 1], layer, it_mut, id_mut, invalid_cleanup_id) ||
                !no_near_acute_at(world, session.net, pts[m], pts[m + 1], layer, it_mut, id_mut, invalid_cleanup_id))
                knees_ok = false;
        }
        if (!knees_ok) continue;
        std::vector<Item> pieces;
        for (std::size_t m = 0; m + 1 < pts.size(); ++m)
            pieces.push_back(make_track_seg(it_mut, pts[m], pts[m + 1], it_mut.shape.radius));
        if (pieces_valid_acute(world, session.net, pieces, layer, it_mut, id_mut, invalid_cleanup_id) &&
            commit_replace_acute(session, {id_mut}, pieces, false))
            return true;
    }
    return false;
}

static bool heal_notch_orientation(CleanupSession& session, std::size_t layer,
                                   std::size_t id_mut, std::size_t id_keep,
                                   const Item& it_mut, const Item& it_keep,
                                   Point v_mut, Point far_mut, Point v_keep, Point far_keep) {
    const World& world = session.world;
    const bool keep_mut = id_keep >= session.audit.fixed_count &&
                          session.owned_set.count(id_keep) != 0 &&
                          session.audit.coupled_ids.count(id_keep) == 0;
    const bool v_mut_deg0 = track_degree_at(world, session.net, v_mut, layer, it_mut, id_mut) == 0;
    const bool v_mut_via = is_via_center_at(world, session.net, v_mut, layer, it_mut);
    if (is_axis_seg(v_keep, far_keep) && v_mut_deg0 && !v_mut_via &&
        session.audit.coupled_ids.count(id_keep) == 0) {
        if (try_notch_axis_projection(session, layer, id_mut, id_keep, it_mut, it_keep,
                                      v_keep, far_keep, far_mut, keep_mut))
            return true;
    }
    std::vector<Point> starts{v_mut};
    if (v_mut_deg0 && !v_mut_via) starts.push_back(v_keep);
    for (const Point start : starts) {
        if (start == far_mut) continue;
        std::vector<std::pair<double, Point>> knees;
        for (const Point k : {Point{far_mut.x, start.y}, Point{start.x, far_mut.y}}) {
            if (k == start || k == far_mut) continue;
            const double exit_cos = dir_cos(start, k, v_keep, far_keep);
            if (exit_cos > orthogonal_exit_max_cos.value) continue;
            knees.emplace_back(std::abs(exit_cos), k);
        }
        std::sort(knees.begin(), knees.end(),
                  [](const std::pair<double, Point>& lhs, const std::pair<double, Point>& rhs) {
                      return lhs.first < rhs.first;
                  });
        for (const auto& [score, k] : knees) {
            (void)score;
            if (try_notch_elbow_paths(session, layer, id_mut, it_mut, start, far_mut, k)) return true;
        }
    }
    return false;
}

static bool heal_notch_pair(CleanupSession& session, std::size_t idA, const Item& itA,
                            std::size_t idB, const Item& itB, bool mutB) {
    const World& world = session.world;
    const std::size_t layer = itA.first;
    const double r_sum = static_cast<double>(itA.shape.radius + itB.shape.radius);
    for (std::size_t endA = 0; endA < 2; ++endA) {
        const Point vA = itA.shape.core[endA], otherA = itA.shape.core[1 - endA];
        for (std::size_t endB = 0; endB < 2; ++endB) {
            const Point vB = itB.shape.core[endB], otherB = itB.shape.core[1 - endB];
            if (vA == vB || otherA == vB || otherB == vA) continue;
            const double gap = length_of(vA, vB);
            if (gap <= 0.0 || gap > r_sum) continue;
            if (has_obtuse_bridge(world, session.net, vA, otherA, vB, otherB, layer, itA, idA, idB)) continue;
            const double u_cos = dir_cos(vA, otherA, vB, otherB);
            if (u_cos <= near_acute_cos_min.value || u_cos >= near_notch_cos_max.value) continue;
            const bool axisA = is_axis_seg(vA, otherA), axisB = is_axis_seg(vB, otherB);
            std::vector<bool> try_a_first;
            if (!mutB) try_a_first.push_back(true);
            else if (!axisA && axisB) try_a_first.push_back(true);
            else if (axisA && !axisB) try_a_first.push_back(false);
            else {
                const double lenA = length_of(vA, otherA), lenB = length_of(vB, otherB);
                const bool a_pref = itA.shape.radius != itB.shape.radius ? (itA.shape.radius < itB.shape.radius)
                                                                         : (lenA <= lenB);
                try_a_first.push_back(a_pref);
                try_a_first.push_back(!a_pref);
            }
            for (const bool a_is_mut : try_a_first) {
                const std::size_t id_mut = a_is_mut ? idA : idB, id_keep = a_is_mut ? idB : idA;
                const Item& it_mut = a_is_mut ? itA : itB;
                const Item& it_keep = a_is_mut ? itB : itA;
                const Point v_mut = a_is_mut ? vA : vB, far_mut = a_is_mut ? otherA : otherB;
                const Point v_keep = a_is_mut ? vB : vA, far_keep = a_is_mut ? otherB : otherA;
                if (heal_notch_orientation(session, layer, id_mut, id_keep, it_mut, it_keep,
                                           v_mut, far_mut, v_keep, far_keep))
                    return true;
            }
        }
    }
    return false;
}

bool heal_acute_notch_pass(CleanupSession& session) {
    const World& world = session.world;
    const std::size_t snap_count = session.audit.owned.size();
    bool pass_changed = false;
    for (std::size_t idx = 0; idx < snap_count; ++idx) {
        const std::size_t idA = session.audit.owned[idx];
        if (idA == invalid_cleanup_id || !world.present(idA) || session.audit.coupled_ids.count(idA) != 0)
            continue;
        const Item itA = world.item(idA);
        if (itA.kind != ItemKind::track || itA.shape.count < 2) continue;
        if (itA.shape.core[0] == itA.shape.core[1]) continue;
        for (const std::size_t idB : world.meeting(itA)) {
            if (!world.present(idA)) break;
            if (idB == idA || !world.present(idB)) continue;
            const Item itB = world.item(idB);
            if (!is_compat_track(itB, session.net, itA.first, itA)) continue;
            const bool mutB = idB >= session.audit.fixed_count &&
                              session.owned_set.count(idB) != 0 &&
                              session.audit.coupled_ids.count(idB) == 0;
            if (mutB && idB < idA) continue;
            if (heal_notch_pair(session, idA, itA, idB, itB, mutB)) {
                pass_changed = true;
                break;
            }
        }
    }
    return pass_changed;
}

static void run_heal_acute_bends_for_net(CleanupSession& session) {
    const std::size_t max_passes = static_cast<std::size_t>(constants::acute_heal_passes.value);
    session.init_owned_set();
    for (std::size_t pass = 0; pass < max_passes; ++pass) {
        bool pass_changed = false;
        if (heal_acute_prune_pass(session)) pass_changed = true;
        if (heal_acute_vertex_pass(session)) pass_changed = true;
        if (heal_acute_notch_pass(session)) pass_changed = true;
        if (!pass_changed) break;
    }
}

std::size_t heal_acute_bends(World& world, std::vector<State>& states,
                             const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_heal_acute_bends_for_net);
}

}
