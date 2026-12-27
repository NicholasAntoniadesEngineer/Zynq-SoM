#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {

using namespace fanout_detail;

bool Engine::_stub_enclosing_taps(const Trunk& trunk, const std::vector<TrunkTap>& taps, std::vector<double>& nodes) {
    if (taps.empty() || net(trunk.net).net_class != "signal") return false;
    const auto entry = std::find_if(pl.plans.begin(), pl.plans.end(),
                                    [&](const auto& e) { return e.first == trunk.net; });
    require(entry != pl.plans.end(), "trunk " + trunk.net + ": taps without plans");
    Box4 reach{taps.front().pin.first, taps.front().pin.second, taps.front().pin.first, taps.front().pin.second};
    for (const auto& tap : taps) for (const auto& p : entry->second.at(tap.path))
        reach = {std::min(reach.x0, p.first), std::min(reach.y0, p.second),
                 std::max(reach.x1, p.first), std::max(reach.y1, p.second)};
    std::set<std::string> own;
    for (const auto& p : net(trunk.net).pins) own.insert(p.ref);
    const auto enclosed = std::count_if(pl.boxes.begin(), pl.boxes.end(), [&](const VisualBox& box) {
        return box.kind == "body" && !box.owner.empty() && box.owner.front() != '#' && !own.count(box.owner)
            && box.x0 > reach.x0 && box.x1 < reach.x1 && box.y0 > reach.y0 && box.y1 < reach.y1;
    });
    if (enclosed <= TRUNK_ENCLOSED_LIMIT) return false;
    std::vector<std::size_t> paths;
    for (const auto& tap : taps) {
        paths.push_back(tap.path);
        const auto node = std::find_if(nodes.begin(), nodes.end(),
                                       [&](double x) { return std::fabs(x - tap.node) < 1e-6; });
        require(node != nodes.end(), "trunk " + trunk.net + ": tap column is missing");
        nodes.erase(node);
    }
    std::sort(paths.rbegin(), paths.rend());
    for (const auto index : paths) entry->second.erase(entry->second.begin() + static_cast<std::ptrdiff_t>(index));
    for (const auto& tap : taps) {
        const bool side = tap.side == "left" || tap.side == "right";
        const int sign = tap.side == "left" || tap.side == "top" ? -1 : 1;
        int rot = tap.side == "left" ? 180 : 0;
        Point end = tap.pin;
        std::vector<Point> stub_path;
        bool seated = false;
        const auto try_seat = [&](double run, int cand_rot) {
            const Point cand = side ? Point{py_round(tap.pin.first + sign * run, 3), tap.pin.second}
                                    : Point{tap.pin.first, py_round(tap.pin.second + sign * run, 3)};
            const bool ok = _spot_free(llabel_box(trunk.net, cand.first, cand.second, cand_rot), TAP_STUB_MARGIN)
                && (side ? _corridor_free(tap.pin.second, tap.pin.first + sign * TAP_STUB_MARGIN, cand.first, {trunk.net})
                         : _corridor_clear_vert(tap.pin.first, tap.pin.second, cand.second, trunk.net));
            if (ok) { end = cand; rot = cand_rot; stub_path = {tap.pin, end}; seated = true; }
            return ok;
        };
        for (int k = 0; k < TAP_STUB_STEPS && !seated; ++k) try_seat(sp.port_run + 2 * U * k, rot);
        if (!seated && sp.refine) {
            const std::array<int, 2> rots = side ? std::array<int, 2>{rot, rot} : std::array<int, 2>{0, 180};
            for (int k = 1; k <= SEAT_SEARCH_STEPS && !seated; ++k) {
                for (const int cand_rot : rots) if (try_seat(2 * U * k, cand_rot)) break;
            }
        }
        if (!seated && sp.refine && !side) {
            if (try_stub_same_net_tap(*this, trunk.net, tap.pin, sign)) continue;
            seated = find_vert_l_stub_label(*this, trunk.net, tap.pin, sign, 1, TAP_STUB_MARGIN, end, rot, stub_path);
        }
        require(seated, "trunk " + trunk.net + ": no free seat for the label of a stubbed tap");
        pl.plan(trunk.net, stub_path);
        llabel(trunk.net, end.first, end.second, rot);
    }
    _bridge(trunk.net);
    return true;
}

double Engine::_trunk_chain_column(const FloatChain& chain, const std::vector<double>& nodes,
                                     double ty, double outside) {
    if (!sp.compact || nodes.empty()) return outside;
    auto [left, right] = _chain_band(chain, -1);
    left += U;
    right += U;
    const double depth = static_cast<double>(chain.legs.size()) * PASSIVE_SPAN + RAIL_SYMBOL_SPAN + 2 * U;
    const double lo = *std::min_element(nodes.begin(), nodes.end());
    const double hi = *std::max_element(nodes.begin(), nodes.end());
    for (double x = gceil(lo + 4 * U); x < hi; x = py_round(x + 2 * U, 3)) {
        if (std::any_of(nodes.begin(), nodes.end(), [&](double n) { return std::fabs(n - x) < 2 * U; })) continue;
        if (_spot_free({x - left, ty + U, x + right, ty + depth}, 0.0)) return x;
    }
    return outside;
}

std::vector<double> Engine::_trunk_leg_taps(const Trunk& trunk, double node) {
    std::vector<Leg> legs;
    for (const auto& leg : series) {
        if (!touches(leg, trunk.net) || _done.count(leg.ref)) continue;
        const auto& far = leg.a == trunk.net ? leg.b : leg.a;
        if (pl.label_bridged.count(far) && net(far).net_class == "signal") legs.push_back(leg);
    }
    if (legs.empty()) return {};
    require(trunk.zone == "below", "trunk " + trunk.net + ": series-leg taps above the sheet — extend the engine");
    double width = 0;
    for (const auto& leg : legs) width = std::max(width, text_wh(leg.a == trunk.net ? leg.b : leg.a).first);
    const double pitch = gceil(width + 4 * U), span = pitch * static_cast<double>(legs.size() - 1);
    const double y0 = trunk.y - 2 * U, y1 = trunk.y + PASSIVE_SPAN + RAIL_SYMBOL_SPAN;
    const auto extent = _extent();
    const double right = gceil(_band_edge(y0, y1, 1, node) + 4 * U);
    const double left = gfloor(_band_edge(y0, y1, -1, node) - pitch - span);
    const double grow_right = std::max(0.0, right + span + pitch - extent.x1);
    const double grow_left = std::max(0.0, extent.x0 - left);
    double x = grow_left < grow_right ? left : right;
    std::vector<double> columns;
    for (const auto& leg : legs) {
        const auto [foot, far] = _vertical_2pin(leg.ref, x, trunk.y, trunk.net, true);
        const Point knee{x, py_round(foot.second + 2 * U, 3)};
        const Point elbow{py_round(x + 2 * U, 3), knee.second};
        pl.plan(far, {foot, knee});
        pl.plan(far, {knee, elbow});
        llabel(far, elbow.first, elbow.second);
        columns.push_back(x);
        x = py_round(x + pitch, 3);
    }
    for (const auto& leg : legs) {
        const auto found = std::find_if(series.begin(), series.end(), [&](const Leg& s) { return s.ref == leg.ref; });
        require(found != series.end(), leg.ref + ": series leg no longer exists");
        series.erase(found);
    }
    return columns;
}

double Engine::_rung_bar_y(const Trunk& trunk) const {
    std::optional<double> row;
    for (const auto& rung : trunk.rungs)
        if (rung.kind == "bottom_far") row = row ? std::max(*row, rung.pin_pt.second) : rung.pin_pt.second;
    require(row.has_value(), trunk.net + ": no bottom_far rung for ladder bar");
    return gceil(*row + 4 * U);
}

std::vector<double> Engine::_ladder_rung(Trunk& trunk, const std::string& far_net, Point pt, Refs legs, double bar) {
    const auto capacitor = [&](const std::string& ref) {
        const auto& id = part(ref).lib_id;
        return id.size() >= 2 && id.compare(id.size() - 2, 2, ":C") == 0;
    };
    std::stable_sort(legs.begin(), legs.end(), [&](const auto& a, const auto& b) { return capacitor(a) < capacitor(b); });
    std::vector<double> cols;
    for (std::size_t i = 0; i < legs.size(); ++i) cols.push_back(py_round(pt.first + i * 6 * U, 3));
    pl.plan(far_net, {pt, {pt.first, bar}});
    for (std::size_t i = 1; i < cols.size(); ++i) pl.plan(far_net, {{cols[i - 1], bar}, {cols[i], bar}});
    llabel(far_net, pt.first + 1.27, bar);
    for (std::size_t i = 0; i < legs.size(); ++i) {
        const double y = py_round(bar + i * 6 * U, 3);
        if (y != bar) pl.plan(far_net, {{cols[i], bar}, {cols[i], y}});
        const auto [far_pt, far] = _vertical_2pin(legs[i], cols[i], y, far_net, true, i % 2 == 0 ? "left" : "right");
        require(far == trunk.net, legs[i] + ": rung does not reach trunk " + trunk.net);
        pl.plan(trunk.net, {far_pt, {cols[i], trunk.y}});
    }
    return cols;
}

std::vector<double> Engine::_side_ladder_rung(Trunk& trunk, const std::string& far_net, Point pt, int sign,
                                              Refs legs, double ty) {
    const auto capacitor = [&](const std::string& ref) {
        const auto& id = part(ref).lib_id;
        return id.size() >= 2 && id.compare(id.size() - 2, 2, ":C") == 0;
    };
    std::stable_sort(legs.begin(), legs.end(), [&](const auto& a, const auto& b) { return capacitor(a) < capacitor(b); });
    const double pitch = gceil(sp.cap_pitch);
    const std::string text_side = sign > 0 ? "right" : "left";
    std::vector<double> cols;
    auto from = pt;
    for (std::size_t i = 0; i < legs.size(); ++i) {
        const double y = py_round(pt.second + i * pitch, 3);
        const double start = from.first + sign * (cols.empty() ? 3 * U : pitch);
        const double x = _free_drop_col(sign, start, y, ty, legs[i], far_net, text_side);
        pl.plan(far_net, {from, {x, pt.second}});
        if (y != pt.second) pl.plan(far_net, {{x, pt.second}, {x, y}});
        const auto [far_pt, far] = _vertical_2pin(legs[i], x, y, far_net, true, text_side);
        require(far == trunk.net, legs[i] + ": rung does not reach trunk " + trunk.net);
        pl.plan(trunk.net, {far_pt, {x, ty}});
        cols.push_back(x);
        from = {x, pt.second};
    }
    llabel(far_net, py_round(pt.first + sign * 2 * U, 3), pt.second, sign > 0 ? 0 : 180);
    return cols;
}

double Engine::_free_drop_col(int sign, double start, double attach_y, double ty,
        const std::string& ref, const std::string& name, const std::string& text_side) {
    const auto& p = part(ref);
    const auto& symbol = lib.get(p.lib_id);
    const auto& attached = pin(symbol, _pin_of_net(ref, name), p.unit);
    const double off = attached.y != 0 ? std::fabs(attached.y) : std::fabs(attached.x);
    const double anchor_y = attach_y + off;
    double x = sign > 0 ? gceil(start) : gfloor(start);
    for (int i = 0; i < 160; ++i) {
        const SchematicPlacedPart placed{ref, p.lib_id, p.value, x, anchor_y, 0, p.footprint, std::nullopt, std::nullopt, p.unit};
        std::vector<VisualBox> boxes{body_box_page(symbol, x, anchor_y, 0, "body", ref, p.unit)};
        const auto pin_boxes = pin_text_boxes(symbol, placed);
        boxes.insert(boxes.end(), pin_boxes.begin(), pin_boxes.end());
        const auto [w, h] = text_wh(p.value);
        boxes.push_back(text_side == "right"
            ? VisualBox{x + 0.7, anchor_y - h / 2, x + 0.7 + w, anchor_y + h / 2, "value", ref}
            : VisualBox{x - 0.7 - w, anchor_y - h / 2, x - 0.7, anchor_y + h / 2, "value", ref});
        if (std::all_of(boxes.begin(), boxes.end(), [&](const auto& b) { return _spot_free(b.bounds(), 0.3); })
            && _spot_free({x - 0.4, attach_y, x + 0.4, ty}, 0.0)
            && _corridor_free(attach_y, x + sign * 0.01, x - sign * 0.4, {name}))
            return x;
        x = py_round(x + sign * 2 * U, 3);
    }
    throw SchematicPlaceError(name + ": no free ladder column from " + number_text(start));
}

void Engine::_collect_trunk_pins(const std::string& ref, double ax, double ay, TrunkMap& jobs, const Handled& rung_keys) {
    for (const auto& [name, trunk] : jobs) {
        (void)name;
        require(bool(trunk), "null trunk job");
        for (const auto& tip : _side_tips(ref))
            if (_on_net(ref, tip.number, trunk->net))
                trunk->direct.push_back({{py_round(ax + tip.point.first, 3), py_round(ay + tip.point.second, 3)}, tip.side});
    }
    for (const auto& tip : _side_tips(ref)) {
        if (!rung_keys.count({ref, tip.number, tip.side})) continue;
        const auto& n = required_net(net_of(ref, tip.number), ref);
        const auto trunk = _rung_of(n.name, jobs);
        require(bool(trunk), n.name + ": no trunk for rung");
        Refs legs;
        for (const auto& leg : series) if (touches(leg, trunk->net) && touches(leg, n.name)) legs.push_back(leg.ref);
        trunk->rungs.push_back({n.name, {py_round(ax + tip.point.first, 3), py_round(ay + tip.point.second, 3)},
                                tip.side, legs, 0.0});
    }
}

}
