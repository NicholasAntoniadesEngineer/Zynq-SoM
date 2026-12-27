#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {
namespace {

using namespace fanout_detail;

struct TrunkJob {
    std::string kind;
    Point pt;
    int sign;
    std::string far;
    Refs legs;
};

std::size_t last_planned_index(const Engine& e, const std::string& net_name) {
    const auto found = std::find_if(e.pl.plans.begin(), e.pl.plans.end(),
                                    [&](const auto& entry) { return entry.first == net_name; });
    require(found != e.pl.plans.end() && !found->second.empty(), "trunk " + net_name + ": tap was not planned");
    return found->second.size() - 1;
}

bool setup_trunk_zone(Engine& e, Trunk& trunk, std::vector<double>& nodes) {
    int votes = 0;
    for (const auto& d : trunk.direct) votes += d.side == "top" ? 1 : d.side == "bottom" ? -1 : 0;
    for (const auto& r : trunk.rungs) if (r.kind == "bottom_far") --votes;
    trunk.zone = votes > 0 ? "above" : "below";
    const auto extent = e._extent();
    const double zone_gap = (e.sp.compact && e.sp.refine) ? 2 * U : 4 * U;
    double ty = trunk.zone == "above" ? e.gfloor(extent.y0 - zone_gap) : e.gceil(extent.y1 + zone_gap);
    if (trunk.zone == "below" && !trunk.rungs.empty()) {
        std::size_t max_legs = 0;
        double max_y = -std::numeric_limits<double>::infinity();
        for (const auto& r : trunk.rungs) {
            max_legs = std::max(max_legs, r.legs.size());
            max_y = std::max(max_y, r.pin_pt.second);
        }
        const double bar = e.gceil(max_y + 4 * U);
        ty = std::max(ty, py_round(bar + 7.62 * max_legs, 3));
    }
    const bool passive_node = e.sp.refine && trunk.direct.empty() && trunk.rungs.empty() && e.pull.contains(trunk.net);
    if (passive_node) ty = e.gceil(ty + PASSIVE_SPAN + (e.sp.compact ? RAIL_SYMBOL_SPAN : 2 * RAIL_SYMBOL_SPAN));
    trunk.y = ty;
    if (passive_node) {
        double x = e.gsnap(extent.x0 + 8 * U);
        for (const auto& [ref, rail_name] : take(e.pull, trunk.net)) {
            nodes.push_back(x);
            const auto [top, far] = e._vertical_2pin(ref, x, ty, trunk.net, false);
            require(far == rail_name, ref + ": pull-up does not reach " + rail_name);
            e.power(far, top.first, top.second, e._power_rot(far, false));
            x = e.gceil(x + e.sp.cap_pitch);
        }
    }
    return passive_node;
}

bool trunk_direct_islet(Engine& e, const std::string& net_name, Point pt, const std::string& side) {
    const bool horiz = side == "left" || side == "right";
    const double dx = side == "left" ? -1.0 : side == "right" ? 1.0 : 0.0;
    const double dy = side == "top" ? -1.0 : side == "bottom" ? 1.0 : 0.0;
    const bool is_port = e.net(net_name).net_class == "port";
    const std::array<int, 2> rots = side == "left" ? std::array<int, 2>{180, 0} : std::array<int, 2>{0, 180};
    for (int step = 1; step <= TAP_STUB_STEPS; ++step) {
        const Point end{py_round(pt.first + dx * step * GRAFT_STEP, 3),
                        py_round(pt.second + dy * step * GRAFT_STEP, 3)};
        const bool wire_ok = horiz
            ? e._corridor_free(pt.second, pt.first + dx * PIN_CLEAR, end.first, {net_name})
            : (e._corridor_clear_vert(pt.first, pt.second, end.second, net_name)
               && e._vband_stem_free(pt.first, std::min(pt.second, end.second) + HOOK_PROBE.value,
                                     std::max(pt.second, end.second) - HOOK_PROBE.value, {net_name}));
        if (!wire_ok || !e._cell_free(end.first, end.second, net_name)) continue;
        for (const int rot : rots) {
            const Box4 lb = is_port ? glabel_box(net_name, end.first, end.second, rot)
                                    : llabel_box(net_name, end.first, end.second, rot);
            if (!e._spot_free(lb)) continue;
            e.pl.plan(net_name, {pt, end});
            if (is_port) e.label(net_name, end.first, end.second, rot);
            else e.llabel(net_name, end.first, end.second, rot);
            e._bridge(net_name);
            return true;
        }
    }
    return false;
}

void collect_trunk_jobs(Engine& e, Trunk& trunk, double ty, std::vector<double>& nodes,
                        std::vector<TrunkTap>& taps, std::vector<TrunkJob>& jobs) {
    for (const auto& d : trunk.direct) {
        if (d.side == "top" || d.side == "bottom") {
            if (e._corridor_clear_vert(d.pin_pt.first, d.pin_pt.second, ty, trunk.net)) {
                e.pl.plan(trunk.net, {d.pin_pt, {d.pin_pt.first, ty}});
                nodes.push_back(d.pin_pt.first);
            } else {
                try {
                    const auto way = e._escape_path(1, d.pin_pt, ty, trunk.net);
                    e.pl.plan(trunk.net, way);
                    nodes.push_back(way.back().first);
                } catch (const SchematicPlaceError&) {
                    if (!e.sp.refine || !trunk_direct_islet(e, trunk.net, d.pin_pt, d.side)) throw;
                    continue;
                }
            }
            taps.push_back({last_planned_index(e, trunk.net), nodes.back(), d.pin_pt, d.side});
        } else {
            jobs.push_back({"direct", d.pin_pt, d.side == "left" ? -1 : 1, {}, {}});
        }
    }
    for (const auto& r : trunk.rungs) {
        if (r.kind == "left" || r.kind == "right") {
            jobs.push_back({r.legs.size() == 1 ? "rung" : "ladder", r.pin_pt, r.kind == "left" ? -1 : 1, r.net, r.legs});
        } else if (trunk.zone == "below") {
            const auto cols = e._ladder_rung(trunk, r.net, r.pin_pt, r.legs, e.gceil(e._rung_bar_y(trunk)));
            nodes.insert(nodes.end(), cols.begin(), cols.end());
        } else {
            const double fx = e._lane_x(-1, ty, r.row + 2 * U, r.pin_pt.first - 3 * U);
            e.pl.plan(r.net, {r.pin_pt, {r.pin_pt.first, r.row}});
            e.pl.plan(r.net, {{r.pin_pt.first, r.row}, {fx, r.row}});
            require(r.legs.size() == 1,
                    trunk.net + ": flank rung with " + std::to_string(r.legs.size()) + " legs — extend the engine");
            if (e.pl.label_bridged.count(r.net)) e.llabel(r.net, py_round(r.pin_pt.first - 2 * U, 3), r.row, 180);
            const auto [pt, far] = e._vertical_2pin(r.legs.front(), fx, r.row, r.net, false, "left");
            require(far == trunk.net, r.legs.front() + ": rung does not reach trunk " + trunk.net);
            e.pl.plan(trunk.net, {pt, {fx, ty}});
            nodes.push_back(fx);
        }
    }
}

void place_trunk_job(Engine& e, Trunk& trunk, const TrunkJob& j, double ty,
                     std::vector<double>& nodes, std::vector<TrunkTap>& taps) {
    if (j.kind == "direct") {
        try {
            const auto way = e._escape_path(j.sign, j.pt, ty, trunk.net);
            e.pl.plan(trunk.net, way);
            nodes.push_back(way.back().first);
            taps.push_back({last_planned_index(e, trunk.net), nodes.back(), j.pt, j.sign < 0 ? "left" : "right"});
        } catch (const SchematicPlaceError&) {
            if (!e.sp.refine || !trunk_direct_islet(e, trunk.net, j.pt, j.sign < 0 ? "left" : "right")) throw;
        }
        return;
    }
    if (j.kind == "ladder") {
        const auto cols = e._side_ladder_rung(trunk, j.far, j.pt, j.sign, j.legs, ty);
        nodes.insert(nodes.end(), cols.begin(), cols.end());
        return;
    }
    std::optional<std::pair<Point, std::string>> hung;
    double fx = 0;
    int lane_sign = j.sign;
    Point from = j.pt;
    for (int lane = 0; !hung && lane < SEAT_SEARCH_STEPS; ++lane) {
        std::optional<double> found;
        for (const int direction : lane == 0 ? std::vector<int>{j.sign, -j.sign} : std::vector<int>{lane_sign})
            if ((found = e._lane_in_dir(direction, from, ty, j.far))) { lane_sign = direction; break; }
        if (!found) break;
        fx = *found;
        const auto saved = e._checkpoint();
        e.pl.plan(j.far, {j.pt, {fx, j.pt.second}});
        const auto placed = e._vertical_2pin(j.legs.front(), fx, j.pt.second, j.far,
                                             !(ty < j.pt.second), lane_sign < 0 ? "left" : "right");
        if (e._boxes_clear_since(saved.mark)) hung = placed;
        else { e._rollback(saved); from = {py_round(fx - lane_sign * U, 3), j.pt.second}; }
    }
    if (!hung) {
        e._rung_islet_drop(j.far, j.pt, j.sign);
        e._rung_islets.push_back({trunk.net, j.far, j.legs.front()});
        return;
    }
    const auto [pt, far] = *hung;
    require(far == trunk.net, j.legs.front() + ": rung does not reach trunk " + trunk.net);
    e.pl.plan(trunk.net, {pt, {fx, ty}});
    nodes.push_back(fx);
}

void draw_trunk_chain(Engine& e, const Trunk& trunk, const ChainPtr& chain, double ty, std::vector<double>& nodes) {
    const auto extent_b = e._extent();
    const double edge = e._band_edge(ty - 2, ty + 24.0, -1, extent_b.x0);
    const double x = e._trunk_chain_column(*chain, nodes, ty, e.gfloor(edge - 4 * U));
    nodes.push_back(x);
    Point cur{x, ty};
    std::string name = trunk.net;
    if (const double over = chain->legs.empty() ? 0.0 : e._pin_overhang(chain->legs.front().ref, trunk.net);
        e.sp.refine && over > 0) {
        cur = {x, py_round(ty + e.gceil(over), 3)};
        e.pl.plan(trunk.net, {{x, ty}, cur});
    }
    for (const auto& leg : chain->legs) {
        const auto next = e._vertical_2pin(leg.ref, x, cur.second, leg.a == name ? leg.a : leg.b, true, "right");
        cur = next.first;
        name = next.second;
        e._chain_mid_features_left(*chain, name, cur);
    }
    if (rail(e.net(name))) {
        const Point end{cur.first, py_round(cur.second + 2 * U, 3)};
        e.pl.plan(name, {cur, end});
        e.power(name, end.first, end.second, e._power_rot(name, true));
    }
}

bool place_trunk_chains_and_hangs(Engine& e, Trunk& trunk, double ty, const std::vector<double>& wired,
                                  bool stubbed, std::vector<double>& nodes) {
    const auto reach = [&](int sign) {
        std::vector<double> columns = nodes;
        if (stubbed) columns.insert(columns.end(), wired.begin(), wired.end());
        if (columns.empty()) return 0.0;
        return sign > 0 ? *std::max_element(columns.begin(), columns.end())
                        : *std::min_element(columns.begin(), columns.end());
    };
    const auto port_tail = [&](const ChainPtr& chain) {
        require(bool(chain), "null trunk chain");
        return !chain->legs.empty() && e.net(chain->legs.back().b).net_class == "port";
    };
    for (const auto& chain : trunk.chains) if (!port_tail(chain)) draw_trunk_chain(e, trunk, chain, ty, nodes);
    bool deferred = false;
    for (const auto& ref : take(e.hang, trunk.net)) {
        const auto ext = e._extent();
        const double right = e.gceil(e._band_edge(ty - 2 * U, ty + 10 * U, 1, reach(1)) + 4 * U);
        const double left = e.gfloor(e._band_edge(ty - 2 * U, ty + 10 * U, -1, reach(-1)) - 4 * U);
        const double grow_r = std::max(0.0, right + 2 * U - ext.x1), grow_l = std::max(0.0, ext.x0 - (left - 2 * U));
        const double x = grow_l < grow_r ? left : right;
        const auto saved = e._checkpoint();
        const auto [pt, far] = e._vertical_2pin(ref, x, ty, trunk.net, true);
        e.power(far, pt.first, pt.second);
        if (e._fault_since(saved.mark)) { e._rollback(saved); e._defer({ref}); deferred = true; }
        else nodes.push_back(x);
    }
    for (const auto& chain : trunk.chains) if (port_tail(chain)) draw_trunk_chain(e, trunk, chain, ty, nodes);
    return deferred;
}

void finalize_trunk_wires_and_labels(Engine& e, Trunk& trunk, double ty, std::vector<double>& nodes,
                                     bool stubbed, bool deferred) {
    std::set<double> unique;
    for (const double x : nodes) unique.insert(py_round(x, 3));
    if (unique.size() == 1) for (const double x : e._trunk_leg_taps(trunk, *unique.begin())) unique.insert(py_round(x, 3));
    nodes.assign(unique.begin(), unique.end());
    const bool bridged_trunk = stubbed || (e.sp.refine && e.pl.label_bridged.count(trunk.net) != 0);
    if (bridged_trunk && nodes.size() < 2) {
        if (!nodes.empty()) e.llabel(trunk.net, nodes.front(), ty, 0);
        return;
    }
    if (deferred && nodes.size() < 2) return;
    require(nodes.size() >= 2, "trunk " + trunk.net + ": fewer than 2 taps after build");
    if (e._needs_flag(trunk.net)) {
        std::size_t widest = 1;
        for (std::size_t i = 2; i < nodes.size(); ++i)
            if (nodes[i] - nodes[i - 1] >= nodes[widest] - nodes[widest - 1]) widest = i;
        const double fx = e.gsnap((nodes[widest - 1] + nodes[widest]) / 2);
        const double dy = trunk.zone == "above" ? -2.54 : 2.54;
        e.pl.plan(trunk.net, {{fx, ty}, {fx, ty + dy}});
        e.flag(trunk.net, fx, ty + dy, trunk.zone == "above" ? 0 : 180);
        unique.insert(fx);
        nodes.assign(unique.begin(), unique.end());
    }
    for (std::size_t i = 1; i < nodes.size(); ++i) e.pl.plan(trunk.net, {{nodes[i - 1], ty}, {nodes[i], ty}});
    if (e.net(trunk.net).net_class == "port") {
        const auto ext = e._extent();
        const double width = Engine::_glabel_len(trunk.net);
        const double grow_r = std::max(0.0, nodes.back() + 2 * U + width - ext.x1);
        const double grow_l = std::max(0.0, ext.x0 - (nodes.front() - 2 * U - width));
        std::vector<std::pair<double, int>> ends{{nodes.back(), 0}, {nodes.front(), 180}};
        if (grow_l < grow_r) std::reverse(ends.begin(), ends.end());
        double nx = 0, lx = 0;
        int rot = 0;
        bool found = false;
        for (int k = 1; k < 12 && !found; ++k) for (const auto& end : ends) {
            nx = end.first;
            rot = end.second;
            lx = py_round(nx + (rot == 0 ? 2 * U * k : -2 * U * k), 3);
            if (e._spot_free(glabel_box(trunk.net, lx, ty, rot), 0.25)
                && e._corridor_free(ty, nx + (rot == 0 ? 1 : -1) * 0.01, lx, {trunk.net})) {
                found = true;
                break;
            }
        }
        e.pl.plan(trunk.net, {{nx, ty}, {lx, ty}});
        e.label(trunk.net, lx, ty, rot);
        return;
    }
    for (const auto& [x, rot] : std::vector<std::pair<double, int>>{
            {nodes.back(), 0}, {nodes.front(), 180}, {nodes.front() + 1.27, 0}})
        if (e._spot_free(llabel_box(trunk.net, x, ty, rot), 0.1)) { e.llabel(trunk.net, x, ty, rot); return; }
    e.llabel(trunk.net, nodes.back(), ty, 0);
}

}

std::shared_ptr<Trunk> Engine::_rung_of(const std::string& name, const TrunkMap& jobs) const {
    for (const auto& [key, trunk] : jobs) {
        (void)key;
        require(bool(trunk), "null trunk job");
        for (const auto& leg : series)
            if (std::set<std::string>{leg.a, leg.b} == std::set<std::string>{name, trunk->net}) return trunk;
    }
    return {};
}

void Engine::_build_trunk(Trunk& trunk) {
    std::vector<double> nodes;
    setup_trunk_zone(*this, trunk, nodes);
    const double ty = trunk.y;
    std::vector<TrunkTap> taps;
    std::vector<TrunkJob> jobs;
    collect_trunk_jobs(*this, trunk, ty, nodes, taps, jobs);
    std::stable_sort(jobs.begin(), jobs.end(), [&](const auto& a, const auto& b) {
        return std::fabs(a.pt.second - ty) < std::fabs(b.pt.second - ty);
    });
    for (const auto& j : jobs) place_trunk_job(*this, trunk, j, ty, nodes, taps);
    const std::vector<double> wired = nodes;
    const bool stubbed = _stub_enclosing_taps(trunk, taps, nodes);
    const bool deferred = place_trunk_chains_and_hangs(*this, trunk, ty, wired, stubbed, nodes);
    finalize_trunk_wires_and_labels(*this, trunk, ty, nodes, stubbed, deferred);
}

}
