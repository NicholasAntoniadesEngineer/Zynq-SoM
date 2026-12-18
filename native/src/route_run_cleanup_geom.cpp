#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <sstream>
#include <map>
#include <random>
#include <set>
#include <numeric>
#include <functional>
#include <limits>
#include <chrono>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
using namespace run_detail;
namespace {

constexpr NamedConstant near_parallel_cos{"near_parallel_cos", 0.985, "ratio", "policy",
    "minimum absolute unit-vector dot product identifying a short near-parallel redundant overlapping track"};
constexpr NamedConstant near_acute_cos_min{"near_acute_cos_min", 0.08, "ratio", "policy",
    "minimum outgoing unit-vector dot product identifying an exposed near-vertex acute copper notch"};
constexpr NamedConstant near_acute_cos_max{"near_acute_cos_max", 0.995, "ratio", "policy",
    "maximum outgoing unit-vector dot product for near-vertex acute micro-loop edge pruning"};
constexpr NamedConstant near_notch_cos_max{"near_notch_cos_max", 0.985, "ratio", "policy",
    "maximum outgoing unit-vector dot product distinguishing a near-vertex acute V-notch from a collinear continuation"};
constexpr NamedConstant orthogonal_exit_max_cos{"orthogonal_exit_max_cos", 0.05, "ratio", "policy",
    "maximum outgoing unit-vector dot product allowed between a reshaped orthogonal exit leg and the kept near-vertex neighbor"};
constexpr NamedConstant elbow_chamfer_div{"elbow_chamfer_div", 2, "ratio", "policy",
    "divisor applied to the shorter L-elbow leg when sizing a forty-five-degree chamfered orthogonal-exit elbow"};
[[maybe_unused]] constexpr std::array route_run_cleanup_geom_local_registry{
    near_parallel_cos, near_acute_cos_min, near_acute_cos_max,
    near_notch_cos_max, orthogonal_exit_max_cos, elbow_chamfer_div};

double dir_cos(Point a0, Point a1, Point b0, Point b1) {
    const double la = length_of(a0, a1);
    const double lb = length_of(b0, b1);
    if (la <= 0.0 || lb <= 0.0) return 0.0;
    const double ax = static_cast<double>(a1.x - a0.x) / la;
    const double ay = static_cast<double>(a1.y - a0.y) / la;
    const double bx = static_cast<double>(b1.x - b0.x) / lb;
    const double by = static_cast<double>(b1.y - b0.y) / lb;
    return ax * bx + ay * by;
}

bool centerline_contact(Point a0, Point a1, Point b0, Point b1) {
    if (a0 == b0 || a0 == b1 || a1 == b0 || a1 == b1) return true;
    if (segment_distance(a0, b0, b1) <= 1.0 || segment_distance(a1, b0, b1) <= 1.0 ||
        segment_distance(b0, a0, a1) <= 1.0 || segment_distance(b1, a0, a1) <= 1.0)
        return true;
    const __int128 rx = static_cast<__int128>(a1.x) - a0.x;
    const __int128 ry = static_cast<__int128>(a1.y) - a0.y;
    const __int128 sx = static_cast<__int128>(b1.x) - b0.x;
    const __int128 sy = static_cast<__int128>(b1.y) - b0.y;
    const __int128 denom = rx * sy - ry * sx;
    if (denom == 0) return false;
    const __int128 qpx = static_cast<__int128>(b0.x) - a0.x;
    const __int128 qpy = static_cast<__int128>(b0.y) - a0.y;
    const __int128 num_t = qpx * sy - qpy * sx;
    const __int128 num_u = qpx * ry - qpy * rx;
    const bool t_ok = denom > 0 ? (num_t >= 0 && num_t <= denom) : (num_t <= 0 && num_t >= denom);
    const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
    return t_ok && u_ok;
}

}

namespace run_detail {

std::size_t snap_butt_joints(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double split_gap = constants::min_split_gap.value;
    std::size_t total_closed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_closed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::map<std::size_t, std::size_t> owned_pos;
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id != invalid && world.present(id)) owned_pos[id] = idx;
        }
        std::map<std::size_t, std::vector<std::size_t>> layer_tracks;
        std::set<std::size_t> seen_tracks;
        const auto add_track = [&](std::size_t id) {
            if (id == invalid || !world.present(id) || !seen_tracks.insert(id).second) return;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) return;
            layer_tracks[item.first].push_back(id);
        };
        for (std::size_t id = 0; id < audit.fixed_count; ++id) add_track(id);
        for (const std::size_t id : audit.owned) add_track(id);
        for (auto& layer_entry : layer_tracks) {
            const std::size_t layer = layer_entry.first;
            std::vector<std::size_t>& tracks = layer_entry.second;
            if (tracks.size() < 2) continue;
            std::map<std::size_t, std::size_t> slot_of;
            for (std::size_t i = 0; i < tracks.size(); ++i) slot_of[tracks[i]] = i;
            std::vector<std::size_t> parent(tracks.size());
            std::iota(parent.begin(), parent.end(), std::size_t{0});
            const auto find_root = [&](std::size_t x) {
                while (parent[x] != x) x = parent[x] = parent[parent[x]];
                return x;
            };
            const auto unite = [&](std::size_t a, std::size_t b) {
                const std::size_t ra = find_root(a), rb = find_root(b);
                if (ra != rb) parent[ra] = rb;
            };
            struct OverlapPair {
                std::size_t i = 0, j = 0;
                double min_dist = 0;
            };
            std::vector<OverlapPair> overlaps;
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const Item& ti = world.item(tracks[i]);
                for (const std::size_t oid : world.meeting(ti)) {
                    const auto found = slot_of.find(oid);
                    if (found == slot_of.end() || found->second <= i) continue;
                    const std::size_t j = found->second;
                    const Item& tj = world.item(tracks[j]);
                    if (!NetAudit::compatible(ti, tj) || !touching(ti.shape, tj.shape)) continue;
                    const double min_d = std::min({
                        segment_distance(ti.shape.core[0], tj.shape.core[0], tj.shape.core[1]),
                        segment_distance(ti.shape.core[1], tj.shape.core[0], tj.shape.core[1]),
                        segment_distance(tj.shape.core[0], ti.shape.core[0], ti.shape.core[1]),
                        segment_distance(tj.shape.core[1], ti.shape.core[0], ti.shape.core[1])
                    });
                    overlaps.push_back({i, j, min_d});
                    if (centerline_contact(ti.shape.core[0], ti.shape.core[1], tj.shape.core[0], tj.shape.core[1])) unite(i, j);
                }
            }
            if (overlaps.empty()) continue;
            std::stable_sort(overlaps.begin(), overlaps.end(), [](const OverlapPair& a, const OverlapPair& b) { return a.min_dist < b.min_dist; });
            std::map<std::tuple<std::size_t, bool, std::string>, std::vector<std::size_t>> anchor_groups;
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const Item& ti = world.item(tracks[i]);
                const std::string skey = ti.sense ? ti.owner : std::string{};
                for (const Point ep : {ti.shape.core[0], ti.shape.core[1]}) {
                    const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, ti.owner, 0, ti.sense, 0};
                    for (const std::size_t oid : world.meeting(probe)) {
                        const Item& o = world.item(oid);
                        if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ti, o)) continue;
                        if ((o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) || (o.kind == ItemKind::via && ep == o.shape.core[0]))
                            anchor_groups[{oid, ti.sense, skey}].push_back(i);
                    }
                }
            }
            for (const auto& [akey, group] : anchor_groups)
                for (std::size_t k = 1; k < group.size(); ++k) unite(group[0], group[k]);
            const auto is_ep_deg1 = [&](Point ep, std::size_t self_id, const Item& self_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, self_item.owner, 0, self_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == self_id) continue;
                    const Item& o = world.item(oid);
                    if (o.net != net || o.kind == ItemKind::keepout || o.first > layer || layer > o.last || !NetAudit::compatible(self_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) return false;
                    if (o.kind == ItemKind::via && ep == o.shape.core[0]) return false;
                    if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == ep || o.shape.core[1] == ep)) return false;
                }
                return true;
            };
            const auto no_acute_at_pt = [&](Point vertex, Point next_pt, const Item& ref_item, std::size_t ignore_id) {
                if (vertex == next_pt) return true;
                const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == ignore_id) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == vertex || q1 == vertex) {
                        const Point q_other = q0 == vertex ? q1 : q0;
                        if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                    }
                }
                return true;
            };
            const auto seg_exists_on_layer = [&](Point a, Point b, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
                }
                return false;
            };
            const auto seg_strictly_crosses = [&](Point a, Point b, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, capsule(a, b, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1 || a == q0 || a == q1 || b == q0 || b == q1) continue;
                    const __int128 c1 = cross128(a, b, q0), c2 = cross128(a, b, q1);
                    const __int128 c3 = cross128(q0, q1, a), c4 = cross128(q0, q1, b);
                    if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) return true;
                }
                return false;
            };
            for (const OverlapPair& ov : overlaps) {
                const std::size_t i = ov.i, j = ov.j;
                if (find_root(i) == find_root(j)) continue;
                if (!world.present(tracks[i]) || !world.present(tracks[j])) continue;
                const Item ta = world.item(tracks[i]), tb = world.item(tracks[j]);
                if (!NetAudit::compatible(ta, tb) || !touching(ta.shape, tb.shape)) continue;
                if (centerline_contact(ta.shape.core[0], ta.shape.core[1], tb.shape.core[0], tb.shape.core[1])) {
                    unite(i, j);
                    continue;
                }
                struct ButtCand {
                    std::size_t g_slot = 0, h_slot = 0;
                    Point ep{}, other_pt{}, raw_target{}, target{};
                    double dist = 0;
                    bool guest_mutable = false, ep_deg1 = false;
                };
                std::vector<ButtCand> cands;
                for (const auto [g_slot, h_slot] : {std::make_pair(i, j), std::make_pair(j, i)}) {
                    const std::size_t g_id = tracks[g_slot], h_id = tracks[h_slot];
                    const Item& g_it = world.item(g_id);
                    const Item& h_it = world.item(h_id);
                    const bool g_mut = owned_pos.count(g_id) != 0 && audit.coupled_ids.count(g_id) == 0;
                    const Point h0 = h_it.shape.core[0], h1 = h_it.shape.core[1];
                    for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                        const Point ep = g_it.shape.core[end_idx];
                        const Point other_pt = g_it.shape.core[1 - end_idx];
                        const Point raw_target = project_along_leg(h0, h1, ep, false);
                        const double d0 = length_of(raw_target, h0), d1 = length_of(raw_target, h1);
                        Point target = raw_target;
                        if (d0 <= split_gap && d0 <= d1) target = h0;
                        else if (d1 <= split_gap) target = h1;
                        cands.push_back({g_slot, h_slot, ep, other_pt, raw_target, target, segment_distance(ep, h0, h1), g_mut, is_ep_deg1(ep, g_id, g_it)});
                    }
                }
                std::sort(cands.begin(), cands.end(), [](const ButtCand& a, const ButtCand& b) {
                    if (std::abs(a.dist - b.dist) > 1.0) return a.dist < b.dist;
                    if (a.guest_mutable != b.guest_mutable) return a.guest_mutable;
                    if (a.ep_deg1 != b.ep_deg1) return a.ep_deg1;
                    return length_of(a.ep, a.target) < length_of(b.ep, b.target);
                });
                for (const ButtCand& c : cands) {
                    if (c.ep == c.target) {
                        unite(i, j);
                        break;
                    }
                    const Item guest = world.item(tracks[c.g_slot]);
                    const Item host = world.item(tracks[c.h_slot]);
                    const Nm bridge_rad = std::min(guest.shape.radius, host.shape.radius);
                    const Point h0 = host.shape.core[0], h1 = host.shape.core[1];
                    const auto try_commit = [&](bool replace_guest, const std::vector<std::tuple<Point, Point, Nm>>& segs) {
                        const std::size_t mark = world.mark();
                        const std::size_t old_id = tracks[c.g_slot];
                        if (!replace_guest) {
                            for (std::size_t si = 0; si < segs.size(); ++si) {
                                const Point sa = std::get<0>(segs[si]), sb = std::get<1>(segs[si]);
                                if (sa == sb) continue;
                                if (seg_exists_on_layer(sa, sb, guest) || seg_strictly_crosses(sa, sb, guest) ||
                                    !no_acute_at_pt(sa, sb, guest, invalid) || !no_acute_at_pt(sb, sa, guest, invalid))
                                    return false;
                                for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
                                    const Point qa = std::get<0>(segs[sj]), qb = std::get<1>(segs[sj]);
                                    if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
                                }
                            }
                        }
                        if (replace_guest) world.remove(old_id);
                        std::vector<std::size_t> laid;
                        bool ok = true;
                        for (const auto& [sa, sb, rad] : segs) {
                            if (sa == sb) continue;
                            Item seg = guest;
                            if (!seg.sense) seg.owner.clear();
                            seg.shape = capsule(sa, sb, rad);
                            if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                ok = false;
                                break;
                            }
                            laid.push_back(world.add(seg));
                        }
                        std::vector<std::size_t> affected{old_id};
                        affected.insert(affected.end(), laid.begin(), laid.end());
                        if (ok && !laid.empty() && (!replace_guest || audit.net_sound_for(affected))) {
                            audit.inherit_terms(old_id, laid);
                            if (replace_guest) {
                                replaced[old_id] = laid;
                                const auto pos_it = owned_pos.find(old_id);
                                if (pos_it != owned_pos.end()) {
                                    audit.owned[pos_it->second] = invalid;
                                    owned_pos.erase(pos_it);
                                }
                                for (const std::size_t nid : laid) {
                                    owned_pos[nid] = audit.owned.size();
                                    audit.owned.push_back(nid);
                                }
                                slot_of.erase(old_id);
                                tracks[c.g_slot] = laid.front();
                                slot_of[laid.front()] = c.g_slot;
                                for (std::size_t k = 1; k < laid.size(); ++k) {
                                    const std::size_t new_slot = tracks.size();
                                    tracks.push_back(laid[k]);
                                    parent.push_back(new_slot);
                                    slot_of[laid[k]] = new_slot;
                                    unite(c.g_slot, new_slot);
                                }
                            } else {
                                for (const std::size_t nid : laid) {
                                    extra_items.push_back(nid);
                                    owned_pos[nid] = audit.owned.size();
                                    audit.owned.push_back(nid);
                                    const std::size_t new_slot = tracks.size();
                                    tracks.push_back(nid);
                                    parent.push_back(new_slot);
                                    slot_of[nid] = new_slot;
                                    unite(c.g_slot, new_slot);
                                }
                            }
                            unite(i, j);
                            ++net_closed;
                            state_changed = true;
                            return true;
                        }
                        world.rollback(mark);
                        return false;
                    };
                    std::vector<Point> targets{c.target};
                    std::array<Point, 2> host_ends = length_of(c.ep, h0) <= length_of(c.ep, h1) ? std::array<Point, 2>{h0, h1} : std::array<Point, 2>{h1, h0};
                    for (const Point& he : host_ends)
                        if (std::find(targets.begin(), targets.end(), he) == targets.end()) targets.push_back(he);
                    bool closed = false;
                    for (const Point& tgt : targets) {
                        if (c.ep == tgt) {
                            unite(i, j);
                            closed = true;
                            break;
                        }
                        if (!closed && c.guest_mutable && c.other_pt != tgt && cross128(c.other_pt, c.ep, tgt) == 0 && dot128(c.other_pt, c.ep, c.ep, tgt) > 0) {
                            closed = try_commit(true, {{c.other_pt, tgt, guest.shape.radius}});
                        }
                        if (!closed && c.guest_mutable && c.ep_deg1 && c.other_pt != tgt) {
                            for (const std::vector<Point>& pts : octilinear_paths(c.other_pt, tgt)) {
                                if (pts.size() < 2) continue;
                                if (pts.size() > 2) {
                                    bool has_micro = false;
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                        if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                    if (has_micro) continue;
                                }
                                if (!no_acute_at_pt(c.other_pt, pts[1], guest, tracks[c.g_slot])) continue;
                                if (tgt == h0 || tgt == h1) {
                                    const Point h_other = tgt == h0 ? h1 : h0;
                                    if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                }
                                std::vector<std::tuple<Point, Point, Nm>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], guest.shape.radius);
                                if (try_commit(true, segs)) {
                                    closed = true;
                                    break;
                                }
                            }
                        }
                        if (!closed && c.guest_mutable && c.ep_deg1 && dot128(c.other_pt, c.ep, c.ep, tgt) < 0) {
                            if (const std::optional<Point> proj = project_strict_inside(c.other_pt, c.ep, tgt)) {
                                for (const std::vector<Point>& pts : octilinear_paths(*proj, tgt)) {
                                    if (pts.size() < 2 || dot128(c.other_pt, *proj, *proj, pts[1]) < 0) continue;
                                    if (pts.size() > 2) {
                                        bool has_micro = false;
                                        for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                            if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                        if (has_micro) continue;
                                    }
                                    if (tgt == h0 || tgt == h1) {
                                        const Point h_other = tgt == h0 ? h1 : h0;
                                        if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                    }
                                    std::vector<std::tuple<Point, Point, Nm>> segs{{c.other_pt, *proj, guest.shape.radius}};
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
                                    if (try_commit(true, segs)) {
                                        closed = true;
                                        break;
                                    }
                                }
                                if (!closed && dot128(c.other_pt, *proj, *proj, tgt) >= 0) {
                                    closed = try_commit(true, {{c.other_pt, *proj, guest.shape.radius}, {*proj, tgt, bridge_rad}});
                                }
                            }
                        }
                        if (!closed && c.ep != tgt) {
                            for (const std::vector<Point>& pts : octilinear_paths(c.ep, tgt)) {
                                if (pts.size() < 2) continue;
                                if (pts.size() > 2) {
                                    bool has_micro = false;
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                        if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                    if (has_micro) continue;
                                }
                                if (dot128(c.other_pt, c.ep, c.ep, pts[1]) < 0) continue;
                                if (tgt == h0 || tgt == h1) {
                                    const Point h_other = tgt == h0 ? h1 : h0;
                                    if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                }
                                std::vector<std::tuple<Point, Point, Nm>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
                                if (try_commit(false, segs)) {
                                    closed = true;
                                    break;
                                }
                            }
                        }
                        if (!closed && c.ep != tgt) {
                            closed = try_commit(false, {{c.ep, tgt, bridge_rad}});
                        }
                        if (!closed && tgt == c.target && c.raw_target != c.target && c.ep != c.raw_target) {
                            closed = try_commit(false, {{c.ep, c.raw_target, bridge_rad}});
                        }
                        if (closed) break;
                    }
                    if (closed) break;
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_closed += net_closed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_closed;
}

std::size_t split_t_junctions(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double split_gap = constants::min_split_gap.value;
    std::size_t total_split = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_splits = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        const auto linked_between = [&](Point a, Point b, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t tid : world.meeting(probe)) {
                const Item& t = world.item(tid);
                if (t.kind != ItemKind::track || t.net != net || t.first != layer || !NetAudit::compatible(ref_item, t) || t.shape.count < 2) continue;
                if ((t.shape.core[0] == a && t.shape.core[1] == b) || (t.shape.core[1] == a && t.shape.core[0] == b)) return true;
            }
            return false;
        };
        const auto ep_unanchored = [&](Point ep, std::size_t other_id, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == other_id) continue;
                const Item& o = world.item(oid);
                if (o.net != net || o.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, o) || o.first > layer || layer > o.last) continue;
                if ((o.kind == ItemKind::pad || o.kind == ItemKind::via) && touching(disc(ep, 0), o.shape)) return false;
                if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == ep || o.shape.core[1] == ep)) return false;
            }
            return true;
        };
        const std::size_t base_count = audit.owned.size();
        for (std::size_t idx = 0; idx < base_count; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item host = world.item(id);
            if (host.kind != ItemKind::track || host.shape.count < 2) continue;
            const Point q0 = host.shape.core[0], q1 = host.shape.core[1];
            if (q0 == q1) continue;
            const bool host_coupled = audit.coupled_ids.count(id) != 0;
            const std::vector<std::size_t> neighbors = world.meeting(host);
            std::vector<std::pair<Point, bool>> splits;
            std::vector<Item> bridges;
            const auto snap_host_pt = [&](Point pt) {
                const double d0 = length_of(pt, q0), d1 = length_of(pt, q1);
                if (d0 <= split_gap && d0 <= d1) return q0;
                if (d1 <= split_gap) return q1;
                return pt;
            };
            const auto already_queued = [&](Point a, Point b) {
                for (const Item& br : bridges) {
                    const Point b0 = br.shape.core[0], b1 = br.shape.core[1];
                    if ((b0 == a && b1 == b) || (b1 == a && b0 == b)) return true;
                }
                return false;
            };
            const auto add_bridge = [&](Point from, Point to, Nm rad, const Item& ref_item, bool closing_butt) {
                if (from == to || linked_between(from, to, host.first, ref_item) || already_queued(from, to)) return true;
                const double dist = length_of(from, to);
                if (!closing_butt && dist < split_gap) return false;
                const auto try_direct = [&]() {
                    if (linked_between(from, to, host.first, ref_item) || already_queued(from, to)) return true;
                    Item seg = ref_item;
                    seg.shape = capsule(from, to, rad);
                    if (within(seg.shape, board.outline, board.rules.edge_clearance) && !world.conflict(seg) && !track_crosses_split(board, seg)) {
                        bridges.push_back(seg);
                        return true;
                    }
                    return false;
                };
                if (dist <= split_gap && closing_butt && try_direct()) return true;
                for (const std::vector<Point>& pts : octilinear_paths(from, to)) {
                    if (pts.size() < 2) continue;
                    if (pts.size() > 2) {
                        bool has_micro = false;
                        for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                            if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                        if (has_micro) continue;
                    }
                    std::vector<Item> cand;
                    bool ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                        if (pts[k] == pts[k + 1]) continue;
                        if (!closing_butt && length_of(pts[k], pts[k + 1]) < split_gap) {
                            ok = false;
                            break;
                        }
                        if (linked_between(pts[k], pts[k + 1], host.first, ref_item) || already_queued(pts[k], pts[k + 1])) continue;
                        Item seg = ref_item;
                        seg.shape = capsule(pts[k], pts[k + 1], rad);
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                            ok = false;
                            break;
                        }
                        cand.push_back(seg);
                    }
                    if (ok) {
                        bridges.insert(bridges.end(), cand.begin(), cand.end());
                        return true;
                    }
                }
                if (dist <= constants::via_direct_snap_limit.value && try_direct()) return true;
                return false;
            };
            const __int128 rx = static_cast<__int128>(q1.x) - q0.x;
            const __int128 ry = static_cast<__int128>(q1.y) - q0.y;
            for (const std::size_t other_id : neighbors) {
                if (other_id == id || !world.present(other_id)) continue;
                const Item& other = world.item(other_id);
                if (other.kind != ItemKind::track || other.net != net || other.first != host.first || !NetAudit::compatible(host, other) || other.shape.count < 2) continue;
                const Point p0 = other.shape.core[0], p1 = other.shape.core[1];
                if (p0 == p1) continue;
                const Nm bridge_rad = std::min(host.shape.radius, other.shape.radius);
                const bool closing_butt = !centerline_contact(q0, q1, p0, p1);
                for (const Point ep : {p0, p1}) {
                    if (ep == q0 || ep == q1) continue;
                    const double d = segment_distance(ep, q0, q1);
                    if (d <= 1.0) {
                        if (cross128(q0, q1, ep) == 0 && dot128(q0, q1, q0, ep) > 0 && dot128(q0, q1, ep, q1) > 0) {
                            splits.emplace_back(ep, true);
                        } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                            const Point target = snap_host_pt(*proj);
                            if (target != q0 && target != q1 && length_of(target, q0) >= split_gap && length_of(target, q1) >= split_gap)
                                splits.emplace_back(target, false);
                        }
                    } else if (d <= static_cast<double>(host.shape.radius + other.shape.radius) && ep_unanchored(ep, other_id, host.first, other)) {
                        if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                            if (length_of(ep, *proj) <= static_cast<double>(host.shape.radius + other.shape.radius)) {
                                const Point target = snap_host_pt(*proj);
                                if (add_bridge(ep, target, bridge_rad, host, closing_butt) && target != q0 && target != q1)
                                    splits.emplace_back(target, false);
                            }
                        }
                    }
                }
                const __int128 sx = static_cast<__int128>(p1.x) - p0.x;
                const __int128 sy = static_cast<__int128>(p1.y) - p0.y;
                const __int128 denom = rx * sy - ry * sx;
                if (denom != 0) {
                    const __int128 qpx = static_cast<__int128>(p0.x) - q0.x;
                    const __int128 qpy = static_cast<__int128>(p0.y) - q0.y;
                    const __int128 num_t = qpx * sy - qpy * sx;
                    const __int128 num_u = qpx * ry - qpy * rx;
                    const bool t_strict = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
                    const bool u_strict = denom > 0 ? (num_u > 0 && num_u < denom) : (num_u < 0 && num_u > denom);
                    if (t_strict && u_strict) {
                        const double t = static_cast<double>(num_t) / static_cast<double>(denom);
                        const Point cross_pt{q0.x + static_cast<Nm>(std::llround(t * static_cast<double>(q1.x - q0.x))),
                                             q0.y + static_cast<Nm>(std::llround(t * static_cast<double>(q1.y - q0.y)))};
                        const Point snapped = snap_host_pt(cross_pt);
                        if (snapped != q0 && snapped != q1) {
                            if (cross128(q0, q1, snapped) == 0 && dot128(q0, q1, q0, snapped) > 0 && dot128(q0, q1, snapped, q1) > 0) {
                                splits.emplace_back(snapped, false);
                            } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, snapped)) {
                                const Point target = snap_host_pt(*proj);
                                if (target != q0 && target != q1) splits.emplace_back(target, false);
                            }
                        }
                    }
                }
            }
            if (splits.empty() && bridges.empty()) continue;
            const auto dist2 = [&](Point p) -> __int128 {
                const __int128 dx = static_cast<__int128>(p.x) - q0.x;
                const __int128 dy = static_cast<__int128>(p.y) - q0.y;
                return dx * dx + dy * dy;
            };
            std::sort(splits.begin(), splits.end(), [&](const std::pair<Point, bool>& a, const std::pair<Point, bool>& b) {
                const __int128 da = dist2(a.first), db = dist2(b.first);
                if (da != db) return da < db;
                if (a.second != b.second) return a.second;
                return a.first.x != b.first.x ? a.first.x < b.first.x : a.first.y < b.first.y;
            });
            std::vector<Point> kept_splits;
            std::vector<bool> kept_exact;
            for (const auto& [pt, is_exact] : splits) {
                if (pt == q0 || pt == q1) continue;
                if (length_of(pt, q0) < split_gap || length_of(pt, q1) < split_gap) continue;
                if (!kept_splits.empty() && pt == kept_splits.back()) {
                    if (is_exact) kept_exact.back() = true;
                    continue;
                }
                if (!kept_splits.empty() && length_of(pt, kept_splits.back()) < split_gap) {
                    if (is_exact && !kept_exact.back()) {
                        kept_splits.back() = pt;
                        kept_exact.back() = true;
                    }
                    continue;
                }
                kept_splits.push_back(pt);
                kept_exact.push_back(is_exact);
            }
            if (kept_splits.empty() && bridges.empty()) continue;
            const std::size_t mark = world.mark();
            std::vector<std::size_t> sub_ids, bridge_ids;
            bool ok = true;
            if (!kept_splits.empty()) {
                std::vector<Point> chain;
                chain.push_back(q0);
                chain.insert(chain.end(), kept_splits.begin(), kept_splits.end());
                chain.push_back(q1);
                world.remove(id);
                for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
                    if (chain[k] == chain[k + 1]) continue;
                    Item seg = host;
                    seg.shape = capsule(chain[k], chain[k + 1], host.shape.radius);
                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                        ok = false;
                        break;
                    }
                    sub_ids.push_back(world.add(seg));
                }
            }
            for (const Item& br : bridges) {
                if (!ok) break;
                if (!within(br.shape, board.outline, board.rules.edge_clearance) || world.conflict(br) || track_crosses_split(board, br)) {
                    ok = false;
                    break;
                }
                bridge_ids.push_back(world.add(br));
            }
            if (ok && (!sub_ids.empty() || !bridge_ids.empty())) {
                if (!sub_ids.empty()) {
                    replaced[id] = sub_ids;
                    audit.owned[idx] = invalid;
                    for (const std::size_t nid : sub_ids) {
                        audit.owned.push_back(nid);
                        if (host_coupled) audit.coupled_ids.insert(nid);
                    }
                }
                for (const std::size_t bid : bridge_ids) {
                    extra_items.push_back(bid);
                    audit.owned.push_back(bid);
                }
                ++net_splits;
                state_changed = true;
            } else {
                world.rollback(mark);
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_split += net_splits;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_split;
}

std::size_t heal_acute_bends(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const std::size_t max_passes = static_cast<std::size_t>(constants::acute_heal_passes.value);
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    const double micro_lim = constants::micro_seg_collapse.value;
    const double cycle_lim = constants::cycle_prune_limit.value;
    const double walk_lim = cycle_lim;
    const double short_bypass_lim = 2.0 * constants::lattice_pitch.value;
    std::size_t total_healed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_healed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> owned_set;
        for (const std::size_t id : audit.owned)
            if (id != invalid && world.present(id)) owned_set.insert(id);
        const auto build_adj = [&]() {
            std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
            for (const std::size_t id : audit.owned) {
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item& item = world.item(id);
                if (item.kind != ItemKind::track || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
            }
            return adj;
        };
        const auto mark_dead = [&](std::size_t id) {
            owned_set.erase(id);
            for (std::size_t& slot : audit.owned)
                if (slot == id) slot = invalid;
        };
        const auto is_via_center = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net == net && o.kind == ItemKind::via && o.first <= layer && layer <= o.last &&
                    NetAudit::compatible(ref_item, o) && v == o.shape.core[0])
                    return true;
            }
            return false;
        };
        const auto is_anchored_vertex = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                if (o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) return true;
                if (o.kind == ItemKind::via && v == o.shape.core[0]) return true;
            }
            return false;
        };
        const auto track_degree_at = [&](Point v, std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
            std::size_t deg = 0;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore_id) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                if (o.shape.core[0] == v || o.shape.core[1] == v) ++deg;
            }
            return deg;
        };
        const auto endpoints_locally_connected = [&](Point p0, Point p1, std::size_t layer, const Item& ref_item, bool allow_overlap_hop = false) {
            if (p0 == p1) return true;
            std::map<std::pair<Nm, Nm>, double> dist;
            std::set<std::pair<double, std::pair<Nm, Nm>>> open;
            const std::pair<Nm, Nm> start{p0.x, p0.y}, goal{p1.x, p1.y};
            dist[start] = 0.0;
            open.insert({0.0, start});
            const Nm probe_rad = allow_overlap_hop ? ref_item.shape.radius : Nm{0};
            while (!open.empty()) {
                const auto [d, uk] = *open.begin();
                open.erase(open.begin());
                if (uk == goal) return true;
                if (d > walk_lim) break;
                const auto dit = dist.find(uk);
                if (dit != dist.end() && d > dit->second) continue;
                const Point u{uk.first, uk.second};
                const Item probe{ItemKind::track, net, layer, layer, disc(u, probe_rad), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(u, 0), o.shape) && touching(disc(p1, 0), o.shape))
                        return true;
                    if (o.kind == ItemKind::via && u == o.shape.core[0] && p1 == o.shape.core[0])
                        return true;
                    if (o.kind != ItemKind::track || o.first != layer || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == u || q1 == u) {
                        const Point nxt = q0 == u ? q1 : q0;
                        const double nd = d + length_of(u, nxt);
                        if (nd > walk_lim) continue;
                        const std::pair<Nm, Nm> nk{nxt.x, nxt.y};
                        const auto nit = dist.find(nk);
                        if (nit == dist.end() || nd < nit->second) {
                            dist[nk] = nd;
                            open.insert({nd, nk});
                        }
                    } else if (allow_overlap_hop) {
                        const double r_sum = static_cast<double>(ref_item.shape.radius + o.shape.radius);
                        if (segment_distance(u, q0, q1) > r_sum) continue;
                        if (segment_distance(p1, q0, q1) <= r_sum && d + length_of(u, p1) <= walk_lim) return true;
                        for (const Point ep : {q0, q1}) {
                            const double step_d = length_of(u, ep);
                            if (step_d > r_sum) continue;
                            const double nd = d + step_d;
                            if (nd > walk_lim) continue;
                            const std::pair<Nm, Nm> nk{ep.x, ep.y};
                            const auto nit = dist.find(nk);
                            if (nit == dist.end() || nd < nit->second) {
                                dist[nk] = nd;
                                open.insert({nd, nk});
                            }
                        }
                    }
                }
            }
            return false;
        };
        const auto count_acute_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            std::vector<Point> dirs;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == v) dirs.push_back(q1);
                else if (q1 == v) dirs.push_back(q0);
            }
            std::size_t count = 0;
            for (std::size_t a = 0; a < dirs.size(); ++a)
                for (std::size_t b = a + 1; b < dirs.size(); ++b)
                    if (dot128(v, dirs[a], v, dirs[b]) > 0) ++count;
            return count;
        };
        const auto no_acute_at = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            if (vertex == next_pt) return true;
            const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto has_obtuse_bridge = [&](Point vA, Point farA, Point vB, Point farB, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            const Item probe{ItemKind::track, net, layer, layer, disc(vA, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2 || !world.present(oid)) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if ((q0 == vA && q1 == vB) || (q1 == vA && q0 == vB)) {
                    if (dot128(vA, vB, vA, farA) <= 0 && dot128(vB, vA, vB, farB) <= 0) return true;
                }
            }
            return false;
        };
        const auto no_near_acute_at = [&](Point v, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            if (v == next_pt) return true;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, ref_item.shape.radius), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2 || !world.present(oid)) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                const double r_sum = static_cast<double>(ref_item.shape.radius + o.shape.radius);
                for (std::size_t end_i = 0; end_i < 2; ++end_i) {
                    const Point qv = o.shape.core[end_i], qfar = o.shape.core[1 - end_i];
                    if (qv == v || qfar == v || next_pt == qv) continue;
                    const double gap = length_of(v, qv);
                    if (gap <= 0.0 || gap > r_sum) continue;
                    const double c = dir_cos(v, next_pt, qv, qfar);
                    if (c > near_acute_cos_min.value && c < near_notch_cos_max.value &&
                        !has_obtuse_bridge(v, next_pt, qv, qfar, layer, ref_item, ignore1, ignore2))
                        return false;
                }
            }
            return true;
        };
        const auto exact_seg_exists = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
            }
            return false;
        };
        const auto strictly_crosses_same_net = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            const Item probe{ItemKind::track, net, layer, layer, capsule(a, b, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1 || a == q0 || a == q1 || b == q0 || b == q1) continue;
                const __int128 c1 = cross128(a, b, q0), c2 = cross128(a, b, q1);
                const __int128 c3 = cross128(q0, q1, a), c4 = cross128(q0, q1, b);
                if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) return true;
            }
            return false;
        };
        const auto pieces_valid = [&](const std::vector<Item>& pieces, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            if (pieces.empty()) return false;
            for (std::size_t pi = 0; pi < pieces.size(); ++pi) {
                const Point pa = pieces[pi].shape.core[0], pb = pieces[pi].shape.core[1];
                if (pa == pb || length_of(pa, pb) < micro_lim) return false;
                if (exact_seg_exists(pa, pb, layer, ref_item, ignore1, ignore2)) return false;
                if (strictly_crosses_same_net(pa, pb, layer, ref_item, ignore1, ignore2)) return false;
                for (std::size_t pj = pi + 1; pj < pieces.size(); ++pj) {
                    const Point qa = pieces[pj].shape.core[0], qb = pieces[pj].shape.core[1];
                    if ((pa == qa && pb == qb) || (pa == qb && pb == qa)) return false;
                }
            }
            return true;
        };
        const auto commit_replace = [&](std::size_t e1, std::size_t e2, const std::vector<Item>& pieces, bool strict_acute = false) {
            const Item ref1 = world.item(e1);
            const Item ref2 = world.item(e2);
            const std::size_t layer = ref1.first;
            std::set<std::pair<Nm, Nm>> local_verts;
            std::size_t acute_before = 0;
            if (strict_acute) {
                if (!pieces_valid(pieces, layer, ref1, e1, e2)) return false;
                local_verts.insert({ref1.shape.core[0].x, ref1.shape.core[0].y});
                local_verts.insert({ref1.shape.core[1].x, ref1.shape.core[1].y});
                local_verts.insert({ref2.shape.core[0].x, ref2.shape.core[0].y});
                local_verts.insert({ref2.shape.core[1].x, ref2.shape.core[1].y});
                for (const Item& piece : pieces) {
                    local_verts.insert({piece.shape.core[0].x, piece.shape.core[0].y});
                    local_verts.insert({piece.shape.core[1].x, piece.shape.core[1].y});
                }
                for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, ref1);
            }
            const std::size_t mark = world.mark();
            world.remove(e1);
            world.remove(e2);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const Item& piece : pieces) {
                if (piece.shape.core[0] == piece.shape.core[1]) continue;
                if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || track_crosses_split(board, piece)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(piece));
            }
            if (ok && !laid.empty()) {
                if (strict_acute) {
                    std::size_t acute_after = 0;
                    for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, ref1);
                    if (!(acute_after < acute_before)) {
                        world.rollback(mark);
                        return false;
                    }
                }
                std::vector<std::size_t> affected{e1, e2};
                affected.insert(affected.end(), laid.begin(), laid.end());
                const bool pour_ok = !state.job.plane || !audit.was_pour_ok || board.rules.layers[layer].kind != LayerKind::plane || world.pour_holds(net);
                if (pour_ok && audit.net_sound_for(affected)) {
                    audit.inherit_terms(e1, laid);
                    audit.inherit_terms(e2, laid);
                    const bool was_coupled = audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0;
                    replaced[e1] = laid;
                    replaced[e2] = laid;
                    mark_dead(e1);
                    mark_dead(e2);
                    for (const std::size_t nid : laid) {
                        audit.owned.push_back(nid);
                        owned_set.insert(nid);
                        if (was_coupled) audit.coupled_ids.insert(nid);
                    }
                    state_changed = true;
                    ++net_healed;
                    return true;
                }
            }
            world.rollback(mark);
            return false;
        };
        const auto commit_replace_one = [&](std::size_t e_mut, const std::vector<Item>& pieces, bool strict_acute = false) {
            const Item ref = world.item(e_mut);
            const std::size_t layer = ref.first;
            std::set<std::pair<Nm, Nm>> local_verts;
            std::size_t acute_before = 0;
            if (strict_acute) {
                if (!pieces_valid(pieces, layer, ref, e_mut, invalid)) return false;
                local_verts.insert({ref.shape.core[0].x, ref.shape.core[0].y});
                local_verts.insert({ref.shape.core[1].x, ref.shape.core[1].y});
                for (const Item& piece : pieces) {
                    local_verts.insert({piece.shape.core[0].x, piece.shape.core[0].y});
                    local_verts.insert({piece.shape.core[1].x, piece.shape.core[1].y});
                }
                for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, ref);
            }
            const std::size_t mark = world.mark();
            world.remove(e_mut);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const Item& piece : pieces) {
                if (piece.shape.core[0] == piece.shape.core[1]) continue;
                if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || track_crosses_split(board, piece)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(piece));
            }
            if (ok && !laid.empty()) {
                if (strict_acute) {
                    std::size_t acute_after = 0;
                    for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, ref);
                    if (!(acute_after < acute_before)) {
                        world.rollback(mark);
                        return false;
                    }
                }
                std::vector<std::size_t> affected{e_mut};
                affected.insert(affected.end(), laid.begin(), laid.end());
                const bool pour_ok = !state.job.plane || !audit.was_pour_ok || board.rules.layers[layer].kind != LayerKind::plane || world.pour_holds(net);
                if (pour_ok && audit.net_sound_for(affected)) {
                    audit.inherit_terms(e_mut, laid);
                    const bool was_coupled = audit.coupled_ids.count(e_mut) != 0;
                    replaced[e_mut] = laid;
                    mark_dead(e_mut);
                    for (const std::size_t nid : laid) {
                        audit.owned.push_back(nid);
                        owned_set.insert(nid);
                        if (was_coupled) audit.coupled_ids.insert(nid);
                    }
                    state_changed = true;
                    ++net_healed;
                    return true;
                }
            }
            world.rollback(mark);
            return false;
        };
        for (std::size_t pass = 0; pass < max_passes; ++pass) {
            bool pass_changed = false;
            {
                const std::size_t snap_count = audit.owned.size();
                for (std::size_t idx = 0; idx < snap_count; ++idx) {
                    const std::size_t id = audit.owned[idx];
                    if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                    const Item item = world.item(id);
                    if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                    const double seg_len = p0 == p1 ? 0.0 : length_of(p0, p1);
                    if (p0 != p1 && seg_len > cycle_lim) continue;
                    const std::size_t acute_before = count_acute_at(p0, item.first, item) + (p0 == p1 ? std::size_t{0} : count_acute_at(p1, item.first, item));
                    const bool touches_acute = acute_before > 0;
                    const bool in_basic_lim = p0 == p1 || seg_len <= (touches_acute ? cycle_lim : micro_lim);
                    bool has_near_parallel_wider = false;
                    bool has_near_parallel_narrower = false;
                    bool has_near_acute = false;
                    if (p0 != p1) {
                        for (const std::size_t oid : world.meeting(item)) {
                            if (oid == id || !world.present(oid)) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != net || o.first != item.first ||
                                !NetAudit::compatible(item, o) || o.shape.count < 2)
                                continue;
                            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                            if (q0 == q1) continue;
                            const double r_sum = static_cast<double>(item.shape.radius + o.shape.radius);
                            const double o_len = length_of(q0, q1);
                            const double abs_cos = std::abs(dir_cos(p0, p1, q0, q1));
                            if (abs_cos >= near_parallel_cos.value &&
                                segment_distance(p0, q0, q1) <= r_sum &&
                                segment_distance(p1, q0, q1) <= r_sum) {
                                const bool o_imm = oid < audit.fixed_count || owned_set.count(oid) == 0 || audit.coupled_ids.count(oid) != 0;
                                const bool o_pref = o.shape.radius > item.shape.radius ||
                                                    (o.shape.radius == item.shape.radius &&
                                                     (o_imm || o_len > seg_len || (o_len == seg_len && oid < id)));
                                if (o_pref) has_near_parallel_wider = true;
                                else if (o_imm || o_len > cycle_lim) has_near_parallel_narrower = true;
                            }
                            for (std::size_t e_self = 0; e_self < 2 && !has_near_acute; ++e_self) {
                                const Point v_self = item.shape.core[e_self], far_self = item.shape.core[1 - e_self];
                                for (std::size_t e_other = 0; e_other < 2; ++e_other) {
                                    const Point v_other = o.shape.core[e_other], far_other = o.shape.core[1 - e_other];
                                    if (length_of(v_self, v_other) > r_sum) continue;
                                    const double c = dir_cos(v_self, far_self, v_other, far_other);
                                    if (c > near_acute_cos_min.value && c < near_acute_cos_max.value) {
                                        has_near_acute = true;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    if (!in_basic_lim && !has_near_parallel_wider && !has_near_parallel_narrower && !has_near_acute) continue;
                    const bool p0_via = is_via_center(p0, item.first, item);
                    const bool p1_via = is_via_center(p1, item.first, item);
                    const bool via_deg_one = (p1_via && !p0_via && track_degree_at(p0, item.first, item, id) == 1) ||
                                             (p0_via && !p1_via && track_degree_at(p1, item.first, item, id) == 1);
                    const bool via_center_protected = (p0_via && track_degree_at(p0, item.first, item, id) == 0) ||
                                                      (p1_via && track_degree_at(p1, item.first, item, id) == 0);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    const std::size_t acute_after = count_acute_at(p0, item.first, item) + (p0 == p1 ? std::size_t{0} : count_acute_at(p1, item.first, item));
                    const bool heals_acute = in_basic_lim && touches_acute && acute_after < acute_before;
                    const bool closes_loop = seg_len <= micro_lim && acute_after <= acute_before && endpoints_locally_connected(p0, p1, item.first, item);
                    bool redundant_overlap = false;
                    bool near_acute_loop = false;
                    if (!via_center_protected && acute_after <= acute_before) {
                        if (has_near_parallel_wider || has_near_parallel_narrower || has_near_acute) {
                            const bool local_conn = endpoints_locally_connected(p0, p1, item.first, item, false);
                            if ((has_near_parallel_wider || has_near_parallel_narrower) && local_conn) redundant_overlap = true;
                            if (has_near_acute && local_conn) near_acute_loop = true;
                        }
                    }
                    const bool basic_ok = (!via_deg_one || heals_acute || closes_loop) && (heals_acute || closes_loop);
                    const bool pour_ok = !state.job.plane || !audit.was_pour_ok || board.rules.layers[item.first].kind != LayerKind::plane || world.pour_holds(net);
                    if ((basic_ok || redundant_overlap || near_acute_loop) && pour_ok && audit.net_sound_for({id})) {
                        gone.insert(id);
                        mark_dead(id);
                        state_changed = true;
                        ++net_healed;
                        pass_changed = true;
                    } else {
                        world.rollback(mark);
                    }
                }
            }
            {
                const std::size_t snap_count = audit.owned.size();
                for (std::size_t idx = 0; idx < snap_count; ++idx) {
                    const std::size_t id = audit.owned[idx];
                    if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                    const Item item = world.item(id);
                    if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                    const double seg_len = p0 == p1 ? 0.0 : length_of(p0, p1);
                    if (p0 == p1 || seg_len > micro_lim) continue;
                    const bool is_sub_micro = seg_len < micro_lim;
                    const std::size_t layer = item.first;
                    const auto incident_at = [&](Point v) {
                        std::vector<std::size_t> out;
                        const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, item.owner, 0, item.sense, 0};
                        for (const std::size_t oid : world.meeting(probe)) {
                            if (oid == id) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                            if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
                        }
                        return out;
                    };
                    const auto has_immutable = [&](const std::vector<std::size_t>& inc_list) {
                        return std::any_of(inc_list.begin(), inc_list.end(), [&](std::size_t oid) {
                            return oid < audit.fixed_count || owned_set.count(oid) == 0 || audit.coupled_ids.count(oid) != 0;
                        });
                    };
                    const std::vector<std::size_t> inc0 = incident_at(p0), inc1 = incident_at(p1);
                    const bool imm0 = has_immutable(inc0), imm1 = has_immutable(inc1);
                    if (imm0 && imm1) continue;
                    const bool anch0 = is_anchored_vertex(p0, layer, item), anch1 = is_anchored_vertex(p1, layer, item);
                    std::vector<std::pair<Point, Point>> orderings;
                    if (imm0) orderings.emplace_back(p0, p1);
                    else if (imm1) orderings.emplace_back(p1, p0);
                    else if (anch0 && !anch1) orderings.emplace_back(p0, p1);
                    else if (anch1 && !anch0) orderings.emplace_back(p1, p0);
                    else if (inc0.size() >= inc1.size()) {
                        orderings.emplace_back(p0, p1);
                        orderings.emplace_back(p1, p0);
                    } else {
                        orderings.emplace_back(p1, p0);
                        orderings.emplace_back(p0, p1);
                    }
                    for (const auto& [keep, drop] : orderings) {
                        if (is_via_center(drop, layer, item)) continue;
                        const std::vector<std::size_t> drop_inc = incident_at(drop);
                        if (has_immutable(drop_inc)) continue;
                        std::set<std::pair<Nm, Nm>> local_verts{{keep.x, keep.y}, {drop.x, drop.y}};
                        for (const std::size_t oid : drop_inc) {
                            const Item& o = world.item(oid);
                            const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                            local_verts.insert({far.x, far.y});
                        }
                        for (const std::size_t oid : incident_at(keep)) {
                            const Item& o = world.item(oid);
                            const Point far = o.shape.core[0] == keep ? o.shape.core[1] : o.shape.core[0];
                            local_verts.insert({far.x, far.y});
                        }
                        std::size_t acute_before = 0;
                        for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, item);
                        const std::size_t mark = world.mark();
                        world.remove(id);
                        std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired_list;
                        bool ok = true;
                        bool breaks_long_oct = false;
                        for (const std::size_t oid : drop_inc) {
                            if (!world.present(oid)) continue;
                            const Item inc = world.item(oid);
                            const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                            world.remove(oid);
                            if (far == keep || exact_seg_exists(far, keep, layer, inc, id, oid)) {
                                rewired_list.emplace_back(oid, std::nullopt);
                                continue;
                            }
                            if (!is_sub_micro && is_octilinear(far, drop) && !is_octilinear(far, keep) && length_of(far, keep) > constants::direct_snap_limit.value)
                                breaks_long_oct = true;
                            Item nw = inc;
                            nw.shape = capsule(far, keep, inc.shape.radius);
                            if (!within(nw.shape, board.outline, board.rules.edge_clearance) || world.conflict(nw) || track_crosses_split(board, nw)) {
                                ok = false;
                                break;
                            }
                            rewired_list.emplace_back(oid, world.add(nw));
                        }
                        std::vector<std::size_t> affected{id};
                        for (const auto& [oid, maybe_new] : rewired_list) {
                            affected.push_back(oid);
                            if (maybe_new) affected.push_back(*maybe_new);
                        }
                        if (ok && audit.net_sound_for(affected)) {
                            std::size_t acute_after = 0;
                            for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, item);
                            if (acute_after <= acute_before && (is_sub_micro || !breaks_long_oct || acute_after < acute_before)) {
                                gone.insert(id);
                                mark_dead(id);
                                for (const auto& [oid, maybe_new] : rewired_list) {
                                    mark_dead(oid);
                                    if (maybe_new) {
                                        audit.inherit_terms(oid, {*maybe_new});
                                        replaced[oid] = {*maybe_new};
                                        audit.owned.push_back(*maybe_new);
                                        owned_set.insert(*maybe_new);
                                    } else {
                                        gone.insert(oid);
                                    }
                                }
                                state_changed = true;
                                ++net_healed;
                                pass_changed = true;
                                break;
                            }
                        }
                        world.rollback(mark);
                    }
                }
            }
            {
                const auto adj = build_adj();
                for (const auto& [key, inc] : adj) {
                    if (inc.size() != 2) continue;
                    const std::size_t e1 = inc[0], e2 = inc[1];
                    if (e1 == e2 || !world.present(e1) || !world.present(e2) || audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0) continue;
                    const Item it1 = world.item(e1), it2 = world.item(e2);
                    if (it1.net != it2.net || it1.first != it2.first || it1.shape.radius != it2.shape.radius || it1.sense != it2.sense || it1.owner != it2.owner) continue;
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    if (is_via_center(v, it1.first, it1)) continue;
                    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                    if (a == b || cross128(a, v, b) != 0 || dot128(a, v, v, b) <= 0) continue;
                    Item merged = it1;
                    merged.shape = capsule(a, b, it1.shape.radius);
                    if (commit_replace(e1, e2, {merged})) pass_changed = true;
                }
            }
            {
                const auto adj = build_adj();
                std::set<std::size_t> touched;
                for (const auto& [key, inc] : adj) {
                    const std::size_t layer = std::get<0>(key);
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    bool anchored = false;
                    std::vector<std::size_t> fixed_inc;
                    const Item v_probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, {}, 0};
                    for (const std::size_t oid : world.meeting(v_probe)) {
                        const Item& o = world.item(oid);
                        if (o.net != net || o.first > layer || layer > o.last) continue;
                        if ((o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) || (o.kind == ItemKind::via && v == o.shape.core[0])) {
                            anchored = true;
                        } else if ((oid < audit.fixed_count || audit.coupled_ids.count(oid) != 0) && o.kind == ItemKind::track && o.first == layer && o.shape.count >= 2 &&
                                   o.shape.core[0] != o.shape.core[1] && (o.shape.core[0] == v || o.shape.core[1] == v)) {
                            if (std::find(fixed_inc.begin(), fixed_inc.end(), oid) == fixed_inc.end()) fixed_inc.push_back(oid);
                        }
                    }
                    if (inc.size() + fixed_inc.size() < 2) continue;
                    const auto make_seg = [&](const Item& base, Point p_from, Point p_to, Nm rad) {
                        Item seg = base;
                        seg.shape = capsule(p_from, p_to, rad);
                        return seg;
                    };
                    bool healed_v = false;
                    const auto try_delete_acute_edge = [&](std::size_t edge_id) -> bool {
                        if (edge_id < audit.fixed_count || !world.present(edge_id) || owned_set.count(edge_id) == 0 || audit.coupled_ids.count(edge_id) != 0)
                            return false;
                        const Item edge_it = world.item(edge_id);
                        if (edge_it.kind != ItemKind::track || edge_it.shape.count < 2) return false;
                        const Point q0 = edge_it.shape.core[0], q1 = edge_it.shape.core[1];
                        if (q0 != q1 && length_of(q0, q1) > cycle_lim) return false;
                        const std::size_t acute_before = count_acute_at(q0, edge_it.first, edge_it) +
                                                         (q0 == q1 ? std::size_t{0} : count_acute_at(q1, edge_it.first, edge_it));
                        if (acute_before == 0) return false;
                        const std::size_t mark = world.mark();
                        world.remove(edge_id);
                        const std::size_t acute_after = count_acute_at(q0, edge_it.first, edge_it) +
                                                        (q0 == q1 ? std::size_t{0} : count_acute_at(q1, edge_it.first, edge_it));
                        if (acute_after < acute_before && audit.net_sound_for({edge_id})) {
                            gone.insert(edge_id);
                            mark_dead(edge_id);
                            touched.insert(edge_id);
                            state_changed = true;
                            ++net_healed;
                            healed_v = true;
                            pass_changed = true;
                            return true;
                        }
                        world.rollback(mark);
                        return false;
                    };
                    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
                        for (std::size_t j = i + 1; j < inc.size() && !healed_v; ++j) {
                            const std::size_t e1 = inc[i], e2 = inc[j];
                            if (e1 == e2 || touched.count(e1) != 0 || touched.count(e2) != 0 || !world.present(e1) || !world.present(e2) ||
                                audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0)
                                continue;
                            const Item it1 = world.item(e1), it2 = world.item(e2);
                            if (it1.sense != it2.sense || (it1.sense && it1.owner != it2.owner)) continue;
                            const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                            const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                            if (a == v || b == v || dot128(v, a, v, b) <= 0) continue;
                            const std::size_t first_del = length_of(v, a) <= length_of(v, b) ? e1 : e2;
                            const std::size_t second_del = first_del == e1 ? e2 : e1;
                            if (try_delete_acute_edge(first_del) || try_delete_acute_edge(second_del)) continue;
                            if (!anchored && inc.size() == 2 && fixed_inc.empty()) {
                                for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                    const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                    for (std::size_t swap = 0; swap < 2 && !healed_v; ++swap) {
                                        const std::size_t eA = swap == 0 ? e1 : e2, eB = swap == 0 ? e2 : e1;
                                        const Item& itA = swap == 0 ? it1 : it2;
                                        const Item& itB = swap == 0 ? it2 : it1;
                                        const Point ptA = swap == 0 ? a : b, ptB = swap == 0 ? b : a;
                                        const double lA = length_of(v, ptA), lB = length_of(v, ptB);
                                        const double d2 = frac * std::min(lA, lB);
                                        const Point p2 = (k == cut_steps && lB <= lA)
                                                             ? ptB
                                                             : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(ptB.x - v.x) * d2 / lB)),
                                                                     v.y + static_cast<Nm>(std::llround(static_cast<double>(ptB.y - v.y) * d2 / lB))};
                                        const Point p1 = project_along_leg(v, ptA, p2, true);
                                        if (p1 == v || p2 == v) continue;
                                        if (ptA != p1 && p1 != p2 && dot128(p1, ptA, p1, p2) > 0) continue;
                                        if (p1 != p2 && p2 != ptB && dot128(p2, p1, p2, ptB) > 0) continue;
                                        const Point first_after_a = ptA != p1 ? p1 : (p1 != p2 ? p2 : ptB);
                                        const Point last_before_b = ptB != p2 ? p2 : (p1 != p2 ? p1 : ptA);
                                        if (first_after_a != ptA && !no_acute_at(ptA, first_after_a, layer, itA, eA, eB)) continue;
                                        if (last_before_b != ptB && !no_acute_at(ptB, last_before_b, layer, itB, eA, eB)) continue;
                                        std::vector<Item> pieces;
                                        if (ptA != p1) pieces.push_back(make_seg(itA, ptA, p1, itA.shape.radius));
                                        if (p1 != p2) pieces.push_back(make_seg(itA, p1, p2, std::max(itA.shape.radius, itB.shape.radius)));
                                        if (p2 != ptB) pieces.push_back(make_seg(itB, p2, ptB, itB.shape.radius));
                                        if (commit_replace(eA, eB, pieces, true)) {
                                            touched.insert(eA);
                                            touched.insert(eB);
                                            healed_v = true;
                                            pass_changed = true;
                                        }
                                    }
                                }
                            } else {
                                const bool first_shorter = length_of(v, a) <= length_of(v, b);
                                for (std::size_t swap = 0; swap < 2 && !healed_v; ++swap) {
                                    const bool use_first_as_short = swap == 0 ? first_shorter : !first_shorter;
                                    const std::size_t e_short = use_first_as_short ? e1 : e2;
                                    const std::size_t e_long = use_first_as_short ? e2 : e1;
                                    const Item& it_short = use_first_as_short ? it1 : it2;
                                    const Item& it_long = use_first_as_short ? it2 : it1;
                                    const Point pt_short = use_first_as_short ? a : b;
                                    const Point pt_long = use_first_as_short ? b : a;
                                    for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                        const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                        const Point p2 = k == cut_steps
                                                             ? pt_short
                                                             : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                                                     v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
                                        const Point p1 = project_along_leg(v, pt_long, p2, false);
                                        if (p1 == v || p2 == v) continue;
                                        if (p1 != p2 && dot128(p1, v, p1, p2) > 0) continue;
                                        if (pt_long != p1 && p1 != p2 && dot128(p1, pt_long, p1, p2) > 0) continue;
                                        if (p1 != p2 && p2 != pt_short && dot128(p2, p1, p2, pt_short) > 0) continue;
                                        const Point short_next = pt_short != p2 ? p2 : p1;
                                        if (short_next != pt_short && !no_acute_at(pt_short, short_next, layer, it_short, e_long, e_short)) continue;
                                        if (p1 == pt_long && p1 != p2 && !no_acute_at(pt_long, p2, layer, it_long, e_long, e_short)) continue;
                                        if (p1 != p2 && !no_acute_at(p1, p2, layer, it_short, e_long, e_short)) continue;
                                        std::vector<Item> pieces;
                                        if (pt_long != p1) pieces.push_back(make_seg(it_long, pt_long, p1, it_long.shape.radius));
                                        if (p1 != v) pieces.push_back(make_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
                                        if (pt_short != p2) pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                        if (p2 != p1) pieces.push_back(make_seg(it_short, p2, p1, it_short.shape.radius));
                                        if (commit_replace(e_long, e_short, pieces, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                            break;
                                        }
                                        if (!healed_v && p2 != p1) {
                                            for (const std::vector<Point>& pts : octilinear_paths(p2, p1)) {
                                                if (pts.size() <= 2) continue;
                                                const Point first_knee = pts[1];
                                                const Point last_knee = pts[pts.size() - 2];
                                                if (pt_short != p2 && dot128(p2, pt_short, p2, first_knee) > 0) continue;
                                                if (pt_short == p2 && !no_acute_at(pt_short, first_knee, layer, it_short, e_long, e_short)) continue;
                                                if (dot128(p1, v, p1, last_knee) > 0) continue;
                                                if (pt_long != p1 && dot128(p1, pt_long, p1, last_knee) > 0) continue;
                                                if (p1 == pt_long && !no_acute_at(pt_long, last_knee, layer, it_long, e_long, e_short)) continue;
                                                std::vector<Item> oct_pieces;
                                                if (pt_long != p1) oct_pieces.push_back(make_seg(it_long, pt_long, p1, it_long.shape.radius));
                                                if (p1 != v) oct_pieces.push_back(make_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
                                                if (pt_short != p2) oct_pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                                for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                                    if (pts[m] != pts[m + 1]) oct_pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                                if (no_acute_at(p1, last_knee, layer, it_short, e_long, e_short) &&
                                                    commit_replace(e_long, e_short, oct_pieces, true)) {
                                                    touched.insert(e_long);
                                                    touched.insert(e_short);
                                                    healed_v = true;
                                                    pass_changed = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    if (!healed_v && dir_cos(v, pt_short, v, pt_long) >= near_parallel_cos.value &&
                                        pt_short != pt_long &&
                                        dot128(pt_short, v, pt_short, pt_long) <= 0 &&
                                        no_acute_at(pt_short, pt_long, layer, it_long, e_long, invalid) &&
                                        no_acute_at(pt_long, pt_short, layer, it_long, e_long, invalid)) {
                                        if (commit_replace_one(e_long, {make_seg(it_long, pt_long, pt_short, it_long.shape.radius)}, true)) {
                                            touched.insert(e_long);
                                            healed_v = true;
                                            pass_changed = true;
                                            break;
                                        }
                                    }
                                    if (!healed_v && length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
                                        no_acute_at(pt_short, pt_long, layer, it_short, e_long, e_short) &&
                                        no_acute_at(pt_long, pt_short, layer, it_long, e_long, e_short)) {
                                        const Nm bypass_rad = std::max(it_long.shape.radius, it_short.shape.radius);
                                        if (commit_replace(e_long, e_short, {make_seg(it_short, pt_short, pt_long, bypass_rad)}, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                        } else if (dot128(pt_long, v, pt_long, pt_short) <= 0 &&
                                                   commit_replace(e_long, e_short, {make_seg(it_long, v, pt_long, it_long.shape.radius), make_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
                        const std::size_t e_short = inc[i];
                        if (touched.count(e_short) != 0 || !world.present(e_short) || audit.coupled_ids.count(e_short) != 0) continue;
                        const Item it_short = world.item(e_short);
                        const Point pt_short = it_short.shape.core[0] == v ? it_short.shape.core[1] : it_short.shape.core[0];
                        if (pt_short == v) continue;
                        for (const std::size_t e_long : fixed_inc) {
                            if (healed_v || !world.present(e_long)) continue;
                            const Item it_long = world.item(e_long);
                            if (!NetAudit::compatible(it_short, it_long)) continue;
                            const Point pt_long = it_long.shape.core[0] == v ? it_long.shape.core[1] : it_long.shape.core[0];
                            if (pt_long == v || dot128(v, pt_short, v, pt_long) <= 0) continue;
                            if (try_delete_acute_edge(e_short)) continue;
                            if (!is_anchored_vertex(pt_short, layer, it_short) &&
                                !(board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(net) &&
                                  board.rules.layers[layer].holds(net, pt_short, it_short.shape.radius, world.plane(layer)))) {
                                std::vector<std::size_t> pt_short_inc;
                                const Item s_probe{ItemKind::track, net, layer, layer, disc(pt_short, 0), 0, it_short.owner, 0, it_short.sense, 0};
                                for (const std::size_t oid : world.meeting(s_probe)) {
                                    if (oid == e_short || !world.present(oid)) continue;
                                    const Item& o = world.item(oid);
                                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(it_short, o) || o.shape.count < 2) continue;
                                    if (o.shape.core[0] == o.shape.core[1]) continue;
                                    if (o.shape.core[0] == pt_short || o.shape.core[1] == pt_short) pt_short_inc.push_back(oid);
                                }
                                if (pt_short_inc.size() == 1) {
                                    const std::size_t e_prev = pt_short_inc.front();
                                    if (e_prev != e_short && touched.count(e_prev) == 0 && e_prev >= audit.fixed_count &&
                                        audit.coupled_ids.count(e_prev) == 0 && owned_set.count(e_prev) != 0) {
                                        const Item it_prev = world.item(e_prev);
                                        if (it_prev.net == it_short.net && it_prev.first == it_short.first &&
                                            it_prev.shape.radius == it_short.shape.radius) {
                                            const Point p_far = it_prev.shape.core[0] == pt_short ? it_prev.shape.core[1] : it_prev.shape.core[0];
                                            if (p_far != pt_short && p_far != v) {
                                                for (const std::vector<Point>& pts : octilinear_paths(p_far, v)) {
                                                    if (pts.size() < 2) continue;
                                                    const Point pen = pts[pts.size() - 2];
                                                    if (dot128(v, pen, v, pt_long) > 0) continue;
                                                    if (!no_acute_at(p_far, pts[1], layer, it_prev, e_prev, e_short)) continue;
                                                    if (!no_acute_at(v, pen, layer, it_short, e_prev, e_short)) continue;
                                                    bool knee_ok = true;
                                                    for (std::size_t m = 1; m + 1 < pts.size() && knee_ok; ++m) {
                                                        if (dot128(pts[m], pts[m - 1], pts[m], pts[m + 1]) > 0 ||
                                                            !no_acute_at(pts[m], pts[m - 1], layer, it_short, e_prev, e_short) ||
                                                            !no_acute_at(pts[m], pts[m + 1], layer, it_short, e_prev, e_short))
                                                            knee_ok = false;
                                                    }
                                                    if (!knee_ok) continue;
                                                    std::vector<Item> pieces;
                                                    for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                                        if (pts[m] != pts[m + 1]) pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                                    if (commit_replace(e_prev, e_short, pieces, true)) {
                                                        touched.insert(e_prev);
                                                        touched.insert(e_short);
                                                        healed_v = true;
                                                        pass_changed = true;
                                                        break;
                                                    }
                                                }
                                                if (!healed_v && p_far != v && dot128(v, p_far, v, pt_long) <= 0 &&
                                                    no_acute_at(p_far, v, layer, it_prev, e_prev, e_short) &&
                                                    no_acute_at(v, p_far, layer, it_short, e_prev, e_short) &&
                                                    commit_replace(e_prev, e_short, {make_seg(it_short, p_far, v, it_short.shape.radius)}, true)) {
                                                    touched.insert(e_prev);
                                                    touched.insert(e_short);
                                                    healed_v = true;
                                                    pass_changed = true;
                                                }
                                                if (healed_v) break;
                                            }
                                        }
                                    }
                                }
                            }
                            for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                const Point p2 = k == cut_steps
                                                     ? pt_short
                                                     : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                                             v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
                                const Point p1 = project_along_leg(v, pt_long, p2, false);
                                if (p1 == v || p2 == v) continue;
                                if (p1 != pt_long && audit.coupled_ids.count(e_long) != 0) continue;
                                if (p1 != p2 && dot128(p1, v, p1, p2) > 0) continue;
                                if (pt_long != p1 && p1 != p2 && dot128(p1, pt_long, p1, p2) > 0) continue;
                                if (p1 != p2 && p2 != pt_short && dot128(p2, p1, p2, pt_short) > 0) continue;
                                const Point short_next = pt_short != p2 ? p2 : p1;
                                if (short_next != pt_short && !no_acute_at(pt_short, short_next, layer, it_short, e_long, e_short)) continue;
                                if (p1 == pt_long && p1 != p2 && !no_acute_at(pt_long, p2, layer, it_long, e_long, e_short)) continue;
                                if (p1 != p2 && !no_acute_at(p1, p2, layer, it_short, e_long, e_short)) continue;
                                std::vector<Item> pieces;
                                if (pt_short != p2) pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                if (p2 != p1) pieces.push_back(make_seg(it_short, p2, p1, it_short.shape.radius));
                                if (commit_replace_one(e_short, pieces, true)) {
                                    touched.insert(e_short);
                                    healed_v = true;
                                    pass_changed = true;
                                    break;
                                }
                                if (!healed_v && p2 != p1) {
                                    for (const std::vector<Point>& pts : octilinear_paths(p2, p1)) {
                                        if (pts.size() <= 2) continue;
                                        const Point first_knee = pts[1];
                                        const Point last_knee = pts[pts.size() - 2];
                                        if (pt_short != p2 && dot128(p2, pt_short, p2, first_knee) > 0) continue;
                                        if (pt_short == p2 && !no_acute_at(pt_short, first_knee, layer, it_short, e_long, e_short)) continue;
                                        if (dot128(p1, v, p1, last_knee) > 0) continue;
                                        if (pt_long != p1 && dot128(p1, pt_long, p1, last_knee) > 0) continue;
                                        if (p1 == pt_long && !no_acute_at(pt_long, last_knee, layer, it_long, e_long, e_short)) continue;
                                        std::vector<Item> oct_pieces;
                                        if (pt_short != p2) oct_pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                        for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                            if (pts[m] != pts[m + 1]) oct_pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                        if (no_acute_at(p1, last_knee, layer, it_short, e_long, e_short) &&
                                            commit_replace_one(e_short, oct_pieces, true)) {
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (!healed_v && length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
                                dot128(pt_long, v, pt_long, pt_short) <= 0 &&
                                no_acute_at(pt_short, pt_long, layer, it_short, e_long, e_short) &&
                                no_acute_at(pt_long, pt_short, layer, it_long, e_long, e_short)) {
                                if (commit_replace_one(e_short, {make_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true)) {
                                    touched.insert(e_short);
                                    healed_v = true;
                                    pass_changed = true;
                                }
                            }
                        }
                    }
                }
            }
            {
                const std::size_t snap_count = audit.owned.size();
                const double split_gap = constants::min_split_gap.value;
                const auto is_axis = [](Point a, Point b) { return a.x == b.x || a.y == b.y; };
                const auto make_seg = [&](const Item& base, Point p_from, Point p_to, Nm rad) {
                    Item seg = base;
                    seg.shape = capsule(p_from, p_to, rad);
                    return seg;
                };
                for (std::size_t idx = 0; idx < snap_count; ++idx) {
                    const std::size_t idA = audit.owned[idx];
                    if (idA == invalid || !world.present(idA) || audit.coupled_ids.count(idA) != 0) continue;
                    const Item itA = world.item(idA);
                    if (itA.kind != ItemKind::track || itA.shape.count < 2) continue;
                    const Point a0 = itA.shape.core[0], a1 = itA.shape.core[1];
                    if (a0 == a1) continue;
                    const std::size_t layer = itA.first;
                    const std::vector<std::size_t> near_ids = world.meeting(itA);
                    bool healed_pair = false;
                    for (const std::size_t idB : near_ids) {
                        if (healed_pair || !world.present(idA)) break;
                        if (idB == idA || !world.present(idB)) continue;
                        const Item itB = world.item(idB);
                        if (itB.kind != ItemKind::track || itB.net != net || itB.first != layer ||
                            !NetAudit::compatible(itA, itB) || itB.shape.count < 2)
                            continue;
                        const Point b0 = itB.shape.core[0], b1 = itB.shape.core[1];
                        if (b0 == b1) continue;
                        const double r_sum = static_cast<double>(itA.shape.radius + itB.shape.radius);
                        const bool mutB = idB >= audit.fixed_count && owned_set.count(idB) != 0 && audit.coupled_ids.count(idB) == 0;
                        if (mutB && idB < idA) continue;
                        for (std::size_t endA = 0; endA < 2 && !healed_pair; ++endA) {
                            const Point vA = itA.shape.core[endA], otherA = itA.shape.core[1 - endA];
                            for (std::size_t endB = 0; endB < 2 && !healed_pair; ++endB) {
                                const Point vB = itB.shape.core[endB], otherB = itB.shape.core[1 - endB];
                                if (vA == vB || otherA == vB || otherB == vA) continue;
                                const double gap = length_of(vA, vB);
                                if (gap <= 0.0 || gap > r_sum) continue;
                                if (has_obtuse_bridge(vA, otherA, vB, otherB, layer, itA, idA, idB)) continue;
                                const double u_cos = dir_cos(vA, otherA, vB, otherB);
                                if (u_cos <= near_acute_cos_min.value || u_cos >= near_notch_cos_max.value) continue;
                                const bool axisA = is_axis(vA, otherA), axisB = is_axis(vB, otherB);
                                std::vector<bool> try_a_first;
                                if (!mutB) {
                                    try_a_first.push_back(true);
                                } else if (!axisA && axisB) {
                                    try_a_first.push_back(true);
                                } else if (axisA && !axisB) {
                                    try_a_first.push_back(false);
                                } else {
                                    const double lenA = length_of(vA, otherA), lenB = length_of(vB, otherB);
                                    const bool a_pref = itA.shape.radius != itB.shape.radius ? (itA.shape.radius < itB.shape.radius) : (lenA <= lenB);
                                    try_a_first.push_back(a_pref);
                                    try_a_first.push_back(!a_pref);
                                }
                                for (const bool a_is_mut : try_a_first) {
                                    if (healed_pair) break;
                                    const std::size_t id_mut = a_is_mut ? idA : idB;
                                    const std::size_t id_keep = a_is_mut ? idB : idA;
                                    const Item& it_mut = a_is_mut ? itA : itB;
                                    const Item& it_keep = a_is_mut ? itB : itA;
                                    const Point v_mut = a_is_mut ? vA : vB;
                                    const Point far_mut = a_is_mut ? otherA : otherB;
                                    const Point v_keep = a_is_mut ? vB : vA;
                                    const Point far_keep = a_is_mut ? otherB : otherA;
                                    const bool keep_mut = id_keep >= audit.fixed_count && owned_set.count(id_keep) != 0 && audit.coupled_ids.count(id_keep) == 0;
                                    const bool v_mut_deg0 = track_degree_at(v_mut, layer, it_mut, id_mut) == 0;
                                    const bool v_mut_via = is_via_center(v_mut, layer, it_mut);
                                    if (is_axis(v_keep, far_keep) && v_mut_deg0 && !v_mut_via && audit.coupled_ids.count(id_keep) == 0) {
                                        if (const std::optional<Point> proj = project_strict_inside(v_keep, far_keep, far_mut)) {
                                            const std::size_t ignore2 = keep_mut ? id_keep : invalid;
                                            if (*proj != far_mut &&
                                                length_of(*proj, far_mut) >= micro_lim &&
                                                length_of(*proj, v_keep) >= split_gap &&
                                                length_of(*proj, far_keep) >= split_gap &&
                                                no_acute_at(far_mut, *proj, layer, it_mut, id_mut, ignore2) &&
                                                no_near_acute_at(far_mut, *proj, layer, it_mut, id_mut, ignore2) &&
                                                no_acute_at(*proj, far_mut, layer, it_mut, id_mut, ignore2) &&
                                                no_near_acute_at(*proj, far_mut, layer, it_mut, id_mut, ignore2)) {
                                                if (keep_mut) {
                                                    const std::vector<Item> pieces{
                                                        make_seg(it_keep, v_keep, *proj, it_keep.shape.radius),
                                                        make_seg(it_keep, *proj, far_keep, it_keep.shape.radius),
                                                        make_seg(it_mut, *proj, far_mut, it_mut.shape.radius)
                                                    };
                                                    if (pieces_valid(pieces, layer, it_mut, id_mut, id_keep) &&
                                                        commit_replace(id_mut, id_keep, pieces, false)) {
                                                        healed_pair = true;
                                                        pass_changed = true;
                                                        break;
                                                    }
                                                } else {
                                                    const std::vector<Item> pieces{make_seg(it_mut, *proj, far_mut, it_mut.shape.radius)};
                                                    if (pieces_valid(pieces, layer, it_mut, id_mut, invalid) &&
                                                        commit_replace_one(id_mut, pieces, false)) {
                                                        healed_pair = true;
                                                        pass_changed = true;
                                                        break;
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    std::vector<Point> starts{v_mut};
                                    if (v_mut_deg0 && !v_mut_via) starts.push_back(v_keep);
                                    for (const Point start : starts) {
                                        if (healed_pair) break;
                                        if (start == far_mut) continue;
                                        std::vector<std::pair<double, Point>> knees;
                                        for (const Point k : {Point{far_mut.x, start.y}, Point{start.x, far_mut.y}}) {
                                            if (k == start || k == far_mut) continue;
                                            const double exit_cos = dir_cos(start, k, v_keep, far_keep);
                                            if (exit_cos > orthogonal_exit_max_cos.value) continue;
                                            knees.emplace_back(std::abs(exit_cos), k);
                                        }
                                        std::sort(knees.begin(), knees.end(), [](const std::pair<double, Point>& lhs, const std::pair<double, Point>& rhs) {
                                            return lhs.first < rhs.first;
                                        });
                                        for (const auto& knee : knees) {
                                            if (healed_pair) break;
                                            const Point k = knee.second;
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
                                                if (c1 != start && c1 != c2 && c2 != far_mut)
                                                    paths.push_back({start, c1, c2, far_mut});
                                            }
                                            paths.push_back({start, k, far_mut});
                                            for (const std::vector<Point>& pts : paths) {
                                                if (pts.size() < 3) continue;
                                                if (!no_acute_at(start, pts[1], layer, it_mut, id_mut, invalid) ||
                                                    !no_near_acute_at(start, pts[1], layer, it_mut, id_mut, invalid) ||
                                                    !no_acute_at(far_mut, pts[pts.size() - 2], layer, it_mut, id_mut, invalid) ||
                                                    !no_near_acute_at(far_mut, pts[pts.size() - 2], layer, it_mut, id_mut, invalid))
                                                    continue;
                                                bool knees_ok = true;
                                                for (std::size_t m = 1; m + 1 < pts.size() && knees_ok; ++m) {
                                                    if (dot128(pts[m], pts[m - 1], pts[m], pts[m + 1]) > 0 ||
                                                        !no_acute_at(pts[m], pts[m - 1], layer, it_mut, id_mut, invalid) ||
                                                        !no_acute_at(pts[m], pts[m + 1], layer, it_mut, id_mut, invalid) ||
                                                        !no_near_acute_at(pts[m], pts[m - 1], layer, it_mut, id_mut, invalid) ||
                                                        !no_near_acute_at(pts[m], pts[m + 1], layer, it_mut, id_mut, invalid))
                                                        knees_ok = false;
                                                }
                                                if (!knees_ok) continue;
                                                std::vector<Item> pieces;
                                                for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                                    pieces.push_back(make_seg(it_mut, pts[m], pts[m + 1], it_mut.shape.radius));
                                                if (pieces_valid(pieces, layer, it_mut, id_mut, invalid) &&
                                                    commit_replace_one(id_mut, pieces, false)) {
                                                    healed_pair = true;
                                                    pass_changed = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!pass_changed) break;
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_healed += net_healed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_healed;
}

std::size_t final_dedup_and_merge(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_swept = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_changes = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        using SegKey = std::tuple<std::size_t, Nm, Nm, Nm, Nm, bool, std::string>;
        const auto make_key = [](const Item& item) -> SegKey {
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            const bool swap = p1.x < p0.x || (p1.x == p0.x && p1.y < p0.y);
            const Point lo = swap ? p1 : p0, hi = swap ? p0 : p1;
            return {item.first, lo.x, lo.y, hi.x, hi.y, item.sense, item.sense ? item.owner : std::string{}};
        };
        std::map<SegKey, Nm> fixed_segs;
        for (std::size_t id = 0; id < audit.fixed_count; ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
            const SegKey key = make_key(item);
            const auto found = fixed_segs.find(key);
            if (found == fixed_segs.end() || item.shape.radius > found->second) fixed_segs[key] = item.shape.radius;
        }
        std::map<SegKey, std::vector<std::size_t>> owned_groups;
        std::map<std::size_t, std::size_t> owned_slot;
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id)) continue;
            owned_slot[id] = idx;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net) continue;
            if (item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) {
                if (audit.coupled_ids.count(id) == 0) {
                    const std::size_t z_mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        state_changed = true;
                        ++net_changes;
                    } else {
                        world.rollback(z_mark);
                    }
                }
                continue;
            }
            owned_groups[make_key(item)].push_back(id);
        }
        for (const auto& [key, group] : owned_groups) {
            const auto fixed_it = fixed_segs.find(key);
            const Nm fixed_r = fixed_it != fixed_segs.end() ? fixed_it->second : Nm{-1};
            std::size_t keep = invalid;
            if (fixed_r >= 0) {
                for (const std::size_t id : group) {
                    if (audit.coupled_ids.count(id) != 0 || world.item(id).shape.radius > fixed_r) {
                        if (keep == invalid || world.item(id).shape.radius > world.item(keep).shape.radius) keep = id;
                    }
                }
            } else if (group.size() > 1) {
                keep = group.front();
                for (std::size_t k = 1; k < group.size(); ++k) {
                    const std::size_t cand = group[k];
                    const bool keep_c = audit.coupled_ids.count(keep) != 0;
                    const bool cand_c = audit.coupled_ids.count(cand) != 0;
                    if ((cand_c && !keep_c) || (cand_c == keep_c && world.item(cand).shape.radius > world.item(keep).shape.radius)) keep = cand;
                }
            } else {
                continue;
            }
            for (const std::size_t id : group) {
                if (id == keep || audit.coupled_ids.count(id) != 0 || !world.present(id)) continue;
                world.remove(id);
                gone.insert(id);
                const auto sit = owned_slot.find(id);
                if (sit != owned_slot.end()) audit.owned[sit->second] = invalid;
                state_changed = true;
                ++net_changes;
            }
        }
        const auto has_via_center = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net == net && o.kind == ItemKind::via && o.first <= layer && layer <= o.last &&
                    NetAudit::compatible(ref_item, o) && v == o.shape.core[0])
                    return true;
            }
            return false;
        };
        const auto run_collinear_merge = [&]() {
            for (bool merged_any = true; merged_any;) {
                merged_any = false;
                std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
                std::set<std::size_t> mutable_ids;
                for (const std::size_t id : audit.owned) {
                    if (id == invalid || !world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                    adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                    adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
                    if (audit.coupled_ids.count(id) == 0) mutable_ids.insert(id);
                }
                for (std::size_t id = 0; id < audit.fixed_count; ++id) {
                    if (!world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                    adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                    adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
                }
                for (const auto& [key, inc] : adj) {
                    if (inc.size() != 2) continue;
                    const std::size_t e1 = inc[0], e2 = inc[1];
                    if (e1 == e2 || !world.present(e1) || !world.present(e2) || mutable_ids.count(e1) == 0 || mutable_ids.count(e2) == 0) continue;
                    const Item it1 = world.item(e1), it2 = world.item(e2);
                    if (it1.net != it2.net || it1.first != it2.first || it1.shape.radius != it2.shape.radius || it1.sense != it2.sense || it1.owner != it2.owner) continue;
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    if (has_via_center(v, it1.first, it1)) continue;
                    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                    if (a == b || cross128(a, v, b) != 0 || dot128(a, v, v, b) <= 0) continue;
                    Item merged = it1;
                    merged.shape = capsule(a, b, it1.shape.radius);
                    if (!within(merged.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, merged)) continue;
                    const std::size_t step_mark = world.mark();
                    world.remove(e1);
                    world.remove(e2);
                    if (world.conflict(merged)) {
                        world.rollback(step_mark);
                        continue;
                    }
                    const std::size_t nid = world.add(merged);
                    audit.inherit_terms(e1, {nid});
                    audit.inherit_terms(e2, {nid});
                    replaced[e1] = {nid};
                    replaced[e2] = {nid};
                    for (std::size_t& slot : audit.owned)
                        if (slot == e1 || slot == e2) slot = invalid;
                    audit.owned.push_back(nid);
                    state_changed = true;
                    merged_any = true;
                    ++net_changes;
                }
            }
        };
        run_collinear_merge();
        const double micro_lim = constants::micro_seg_collapse.value;
        bool has_sub_micro = false;
        for (const std::size_t id : audit.owned) {
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item& item = world.item(id);
            if (item.kind == ItemKind::track && item.net == net && item.shape.count >= 2 &&
                item.shape.core[0] != item.shape.core[1] && length_of(item.shape.core[0], item.shape.core[1]) < micro_lim) {
                has_sub_micro = true;
                break;
            }
        }
        if (has_sub_micro) {
            std::set<std::size_t> owned_set;
            for (const std::size_t id : audit.owned)
                if (id != invalid && world.present(id)) owned_set.insert(id);
            const auto mark_dead = [&](std::size_t id) {
                owned_set.erase(id);
                for (std::size_t& slot : audit.owned)
                    if (slot == id) slot = invalid;
            };
            const auto is_anchored_v = [&](Point v, std::size_t layer, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) return true;
                    if (o.kind == ItemKind::via && v == o.shape.core[0]) return true;
                }
                return false;
            };
            const auto count_acute_v = [&](Point v, std::size_t layer, const Item& ref_item) {
                std::vector<Point> dirs;
                const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == v) dirs.push_back(q1);
                    else if (q1 == v) dirs.push_back(q0);
                }
                std::size_t count = 0;
                for (std::size_t a = 0; a < dirs.size(); ++a)
                    for (std::size_t b = a + 1; b < dirs.size(); ++b)
                        if (dot128(v, dirs[a], v, dirs[b]) > 0) ++count;
                return count;
            };
            const auto exact_seg_present = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
                const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == ignore1 || oid == ignore2) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
                }
                return false;
            };
            bool contracted_any = false;
            const std::size_t snap_count = audit.owned.size();
            for (std::size_t idx = 0; idx < snap_count; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item item = world.item(id);
                if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2) continue;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                if (p0 == p1 || length_of(p0, p1) >= micro_lim) continue;
                const std::size_t layer = item.first;
                const auto incident_at = [&](Point v) {
                    std::vector<std::size_t> out;
                    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t oid : world.meeting(probe)) {
                        if (oid == id) continue;
                        const Item& o = world.item(oid);
                        if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                        if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
                    }
                    return out;
                };
                const auto has_immutable = [&](const std::vector<std::size_t>& inc_list) {
                    return std::any_of(inc_list.begin(), inc_list.end(), [&](std::size_t oid) {
                        return oid < audit.fixed_count || owned_set.count(oid) == 0 || audit.coupled_ids.count(oid) != 0;
                    });
                };
                const std::vector<std::size_t> inc0 = incident_at(p0), inc1 = incident_at(p1);
                const bool imm0 = has_immutable(inc0), imm1 = has_immutable(inc1);
                if (imm0 && imm1) continue;
                const bool anch0 = is_anchored_v(p0, layer, item), anch1 = is_anchored_v(p1, layer, item);
                std::vector<std::pair<Point, Point>> orderings;
                if (imm0) orderings.emplace_back(p0, p1);
                else if (imm1) orderings.emplace_back(p1, p0);
                else if (anch0 && !anch1) orderings.emplace_back(p0, p1);
                else if (anch1 && !anch0) orderings.emplace_back(p1, p0);
                else if (inc0.size() >= inc1.size()) {
                    orderings.emplace_back(p0, p1);
                    orderings.emplace_back(p1, p0);
                } else {
                    orderings.emplace_back(p1, p0);
                    orderings.emplace_back(p0, p1);
                }
                for (const auto& [keep, drop] : orderings) {
                    if (has_via_center(drop, layer, item)) continue;
                    const std::vector<std::size_t> drop_inc = incident_at(drop);
                    if (has_immutable(drop_inc)) continue;
                    std::set<std::pair<Nm, Nm>> local_verts{{keep.x, keep.y}, {drop.x, drop.y}};
                    for (const std::size_t oid : drop_inc) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                        local_verts.insert({far.x, far.y});
                    }
                    for (const std::size_t oid : incident_at(keep)) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == keep ? o.shape.core[1] : o.shape.core[0];
                        local_verts.insert({far.x, far.y});
                    }
                    std::size_t acute_before = 0;
                    for (const auto& [vx, vy] : local_verts) acute_before += count_acute_v({vx, vy}, layer, item);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired_list;
                    bool ok = true;
                    for (const std::size_t oid : drop_inc) {
                        if (!world.present(oid)) continue;
                        const Item inc = world.item(oid);
                        const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                        world.remove(oid);
                        if (far == keep || exact_seg_present(far, keep, layer, inc, id, oid)) {
                            rewired_list.emplace_back(oid, std::nullopt);
                            continue;
                        }
                        Item nw = inc;
                        nw.shape = capsule(far, keep, inc.shape.radius);
                        if (!within(nw.shape, board.outline, board.rules.edge_clearance) || world.conflict(nw) || track_crosses_split(board, nw)) {
                            ok = false;
                            break;
                        }
                        rewired_list.emplace_back(oid, world.add(nw));
                    }
                    std::vector<std::size_t> affected{id};
                    for (const auto& [oid, maybe_new] : rewired_list) {
                        affected.push_back(oid);
                        if (maybe_new) affected.push_back(*maybe_new);
                    }
                    if (ok && audit.net_sound_for(affected)) {
                        std::size_t acute_after = 0;
                        for (const auto& [vx, vy] : local_verts) acute_after += count_acute_v({vx, vy}, layer, item);
                        if (acute_after <= acute_before) {
                            gone.insert(id);
                            mark_dead(id);
                            for (const auto& [oid, maybe_new] : rewired_list) {
                                mark_dead(oid);
                                if (maybe_new) {
                                    audit.inherit_terms(oid, {*maybe_new});
                                    replaced[oid] = {*maybe_new};
                                    audit.owned.push_back(*maybe_new);
                                    owned_set.insert(*maybe_new);
                                } else {
                                    gone.insert(oid);
                                }
                            }
                            state_changed = true;
                            contracted_any = true;
                            ++net_changes;
                            break;
                        }
                    }
                    world.rollback(mark);
                }
            }
            if (contracted_any) run_collinear_merge();
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_swept += net_changes;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_swept;
}

std::size_t contract_sub_micron(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double seg_lim = constants::sub_micron_seg_limit.value;
    const double acute_cos = constants::sub_micron_acute_cos.value;
    std::size_t total = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const auto is_short = [&](std::size_t id) {
            if (id == invalid || !world.present(id)) return false;
            const Item& item = world.item(id);
            return item.kind == ItemKind::track && item.net == net && item.shape.count >= 2 && item.shape.core[0] != item.shape.core[1] &&
                   length_of(item.shape.core[0], item.shape.core[1]) < seg_lim;
        };
        if (std::none_of(audit.owned.begin(), audit.owned.end(), is_short)) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_changes = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        const std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> owned_set;
        for (const std::size_t id : audit.owned)
            if (id != invalid && world.present(id)) owned_set.insert(id);
        const auto mark_dead = [&](std::size_t id) {
            owned_set.erase(id);
            for (std::size_t& slot : audit.owned)
                if (slot == id) slot = invalid;
        };
        const auto incident_at = [&](Point v, std::size_t layer, const Item& ref_item, std::size_t self) {
            std::vector<std::size_t> out;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == self) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
            }
            return out;
        };
        const auto anchored_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                if (o.kind == ItemKind::via && o.shape.core[0] == v) return true;
            }
            return false;
        };
        const auto acute_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            std::vector<Point> dirs;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == v) dirs.push_back(q1);
                else if (q1 == v) dirs.push_back(q0);
            }
            std::size_t count = 0;
            for (std::size_t a = 0; a < dirs.size(); ++a)
                for (std::size_t b = a + 1; b < dirs.size(); ++b) {
                    const double la = length_of(v, dirs[a]), lb = length_of(v, dirs[b]);
                    if (la <= 0.0 || lb <= 0.0) continue;
                    const double cosine = (static_cast<double>(dirs[a].x - v.x) * static_cast<double>(dirs[b].x - v.x) +
                                           static_cast<double>(dirs[a].y - v.y) * static_cast<double>(dirs[b].y - v.y)) / (la * lb);
                    if (cosine > acute_cos) ++count;
                }
            return count;
        };
        for (bool again = true; again;) {
            again = false;
            const std::size_t scan = audit.owned.size();
            for (std::size_t idx = 0; idx < scan; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (!is_short(id)) continue;
                const Item item = world.item(id);
                const std::size_t layer = item.first;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                const std::vector<std::size_t> inc0 = incident_at(p0, layer, item, id), inc1 = incident_at(p1, layer, item, id);
                const auto immovable = [&](const std::vector<std::size_t>& inc) {
                    return std::any_of(inc.begin(), inc.end(), [&](std::size_t oid) {
                        return oid < audit.fixed_count || owned_set.count(oid) == 0;
                    });
                };
                const bool fix0 = immovable(inc0) || anchored_at(p0, layer, item), fix1 = immovable(inc1) || anchored_at(p1, layer, item);
                std::vector<std::pair<Point, Point>> orderings;
                if (!fix1) orderings.emplace_back(p0, p1);
                if (!fix0) orderings.emplace_back(p1, p0);
                if (!fix0 && !fix1 && inc1.size() > inc0.size()) std::swap(orderings.front(), orderings.back());
                for (const auto& ordering : orderings) {
                    const Point keep = ordering.first, drop = ordering.second;
                    const std::vector<std::size_t> drop_inc = drop == p1 ? inc1 : inc0;
                    std::set<std::pair<Nm, Nm>> local{{keep.x, keep.y}, {drop.x, drop.y}};
                    for (const std::size_t oid : drop_inc) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                        local.insert({far.x, far.y});
                    }
                    std::size_t acute_before = 0;
                    for (const auto& [vx, vy] : local) acute_before += acute_at({vx, vy}, layer, item);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    bool ok = true;
                    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired;
                    for (const std::size_t oid : drop_inc) {
                        if (!world.present(oid)) continue;
                        const Item inc = world.item(oid);
                        const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                        world.remove(oid);
                        const std::vector<std::size_t> at_keep = incident_at(keep, layer, inc, invalid);
                        const bool duplicate = std::any_of(at_keep.begin(), at_keep.end(), [&](std::size_t kid) {
                            const Item& k = world.item(kid);
                            return (k.shape.core[0] == far && k.shape.core[1] == keep) || (k.shape.core[1] == far && k.shape.core[0] == keep);
                        });
                        if (far == keep || duplicate) {
                            rewired.emplace_back(oid, std::nullopt);
                            continue;
                        }
                        Item moved = inc;
                        moved.shape = capsule(far, keep, inc.shape.radius);
                        if (!within(moved.shape, board.outline, board.rules.edge_clearance) || world.conflict(moved) || track_crosses_split(board, moved)) {
                            ok = false;
                            break;
                        }
                        rewired.emplace_back(oid, world.add(moved));
                    }
                    std::vector<std::size_t> affected{id};
                    for (const auto& [oid, made] : rewired) {
                        affected.push_back(oid);
                        if (made) affected.push_back(*made);
                    }
                    if (ok && audit.net_sound_for(affected)) {
                        std::size_t acute_after = 0;
                        for (const auto& [vx, vy] : local) acute_after += acute_at({vx, vy}, layer, item);
                        if (acute_after <= acute_before) {
                            gone.insert(id);
                            audit.coupled_ids.erase(id);
                            mark_dead(id);
                            for (const auto& [oid, made] : rewired) {
                                const bool was_coupled = audit.coupled_ids.erase(oid) != 0;
                                mark_dead(oid);
                                if (made) {
                                    audit.inherit_terms(oid, {*made});
                                    replaced[oid] = {*made};
                                    audit.owned.push_back(*made);
                                    owned_set.insert(*made);
                                    if (was_coupled) audit.coupled_ids.insert(*made);
                                } else {
                                    gone.insert(oid);
                                }
                            }
                            state_changed = true;
                            again = true;
                            ++net_changes;
                            break;
                        }
                    }
                    world.rollback(mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total += net_changes;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total;
}

}

}
