#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {
namespace {

using namespace fanout_detail;

void fan_single_rail_run(Engine& e, const RailPin& item, const CircuitNetIr& n, double jx,
                         const SymbolDef& symbol, int sign, const std::vector<Point>& rows) {
    const auto pt = item.point;
    bool above = false, below = false;
    for (const auto& p : rows) if (p != pt) {
        above |= p.second < pt.second - 1e-6;
        below |= p.second > pt.second + 1e-6;
    }
    double jxc = jx;
    if (above && below) {
        int rot = sign < 0 ? 90 : 270;
        auto body = body_box_page(symbol, jx, pt.second, rot, "body", "?");
        if ((sign < 0 && body.x1 > jx + 0.01) || (sign > 0 && body.x0 < jx - 0.01)) rot = (rot + 180) % 360;
        const double width = text_wh(n.name).first;
        double vx = 0;
        for (int k = 0; k < 40; ++k) {
            jxc = py_round(jx + sign * k * 2 * U, 3);
            body = body_box_page(symbol, jxc, pt.second, rot, "body", "?");
            vx = sign < 0 ? body.x0 - 0.42 - width / 2 : body.x1 + 0.42 + width / 2;
            if (e._spot_free(body.bounds()) && e._spot_free(centered_box(n.name, vx, pt.second))
                && e._corridor_free(pt.second, pt.first + sign * 0.01, jxc, {n.name}))
                break;
        }
        e.pl.plan(n.name, {pt, {jxc, pt.second}});
        e._power_at(n.name, jxc, pt.second, rot, Point{vx, pt.second});
        return;
    }
    bool up = n.net_class == "power";
    if (up && above && !below) up = false;
    else if (!up && below && !above) up = true;
    const double dy = up ? -5.08 : 5.08;
    const int rot = (n.net_class == "ground") != up ? 0 : 180;
    Point end;
    for (int k = 0; k < 40; ++k) {
        jxc = py_round(jx + sign * k * 2 * U, 3);
        end = {jxc, pt.second + dy};
        const auto vp = value_anchor(symbol, end.first, end.second, rot);
        const auto body = body_box_page(symbol, end.first, end.second, rot, "body", "?");
        const double lo = std::min(pt.second, end.second), hi = std::max(pt.second, end.second);
        if (e._spot_free(centered_box(n.name, vp.first, vp.second)) && e._spot_free(body.bounds())
            && e._spot_free({jxc - 0.1, lo + 0.2, jxc + 0.1, hi - 0.2}, 0.0)
            && e._corridor_free(pt.second, pt.first + sign * 0.01, jxc, {n.name}))
            break;
    }
    e.pl.plan(n.name, {pt, {jxc, pt.second}, end});
    e.power(n.name, end.first, end.second, rot);
}

void fan_multi_rail_run(Engine& e, const std::vector<RailPin>& run, const CircuitNetIr& n, double jx,
                        const SymbolDef& symbol, int sign) {
    std::vector<double> ys;
    std::set<double> own;
    for (const auto& item : run) {
        ys.push_back(item.point.second);
        own.insert(py_round(item.point.second, 3));
    }
    struct Candidate { bool clear; double end_y; int rotation; double x; };
    std::optional<Candidate> best, fallback;
    const bool ground = n.net_class == "ground";
    for (const bool top : {!ground, ground}) {
        const double end_y = top ? ys.front() : ys.back();
        const int rot = ground != top ? 0 : 180;
        bool seated = false;
        double jxc = jx;
        for (int k = 0; k < 40; ++k) {
            jxc = py_round(jx + sign * k * 2 * U, 3);
            const auto vp = value_anchor(symbol, jxc, end_y, rot);
            const auto vbox = centered_box(n.name, vp.first, vp.second);
            const auto body = body_box_page(symbol, jxc, end_y, rot, "body", "?").bounds();
            bool rows_clear = true;
            for (const auto row : e._sig_rows)
                if (!own.count(row) && ((vbox.y0 - 1e-6 < row && row < vbox.y1 + 1e-6)
                                        || (body.y0 - 1e-6 < row && row < body.y1 + 1e-6)))
                    rows_clear = false;
            bool ok = e._spot_free(vbox) && e._spot_free(body) && rows_clear
                && e._spot_free({jxc - 0.1, ys.front() + 0.1, jxc + 0.1, ys.back() - 0.1}, 0.0);
            if (ok) for (const auto y : ys)
                if (!e._corridor_free(y, run.front().point.first + sign * 0.01, jxc, {n.name})) { ok = false; break; }
            if (!ok) continue;
            const bool clear = e._foreign_rows_clear(body, n.name, own) && e._foreign_rows_clear(vbox, n.name, own);
            if (!best || (clear && !best->clear)) best = Candidate{clear, end_y, rot, jxc};
            seated = true;
            break;
        }
        if (!seated) fallback = Candidate{false, end_y, rot, jxc};
        if (best && best->clear) break;
    }
    const auto choice = best ? *best : *fallback;
    for (const auto& item : run) e.pl.plan(n.name, {item.point, {choice.x, item.point.second}});
    for (std::size_t i = 1; i < ys.size(); ++i) e.pl.plan(n.name, {{choice.x, ys[i - 1]}, {choice.x, ys[i]}});
    e.power(n.name, choice.x, choice.end_y, choice.rotation);
}

}

int Engine::_power_rot(const std::string& name, bool downward) const {
    return (net(name).net_class == "ground") == downward ? 0 : 180;
}

int Engine::_rail_rot(const std::string& name, const std::string& side) const {
    return (net(name).net_class == "ground") == (side == "bottom") ? 0 : 180;
}

void Engine::_rail_stub(const std::string& name, Point pt, const std::string& side) {
    const double dy = side == "top" ? -2.54 : 2.54;
    const auto& symbol = lib.get(_power_lib(name));
    const int rot = _rail_rot(name, side);
    for (const int k : {1, 2, 3, 4, 5, 6, 8})
        for (const double dx : {0.0, 5.08, -5.08, 10.16, -10.16, 15.24, -15.24, 20.32, -20.32, 25.4, -25.4}) {
            const Point end{py_round(pt.first + dx, 3), py_round(pt.second + dy * k, 3)};
            const auto vp = value_anchor(symbol, end.first, end.second, rot);
            const auto body = body_box_page(symbol, end.first, end.second, rot, "body", "?");
            const double lo = std::min(pt.second, end.second), hi = std::max(pt.second, end.second);
            bool ok = _spot_free(centered_box(name, vp.first, vp.second)) && _spot_free(body.bounds())
                && _vband_stem_free(pt.first, lo + 0.2, hi - 0.2, {name})
                && _spot_free({pt.first - 0.15, lo + 0.2, pt.first + 0.15, hi - 0.2}, 0.0);
            if (ok && dx != 0) ok = _spot_free({std::min(pt.first, end.first), end.second - 0.5,
                                               std::max(pt.first, end.first), end.second + 0.5}, 0.0);
            if (!ok) continue;
            if (dx == 0) pl.plan(name, {pt, end});
            else pl.plan(name, {pt, {pt.first, end.second}, end});
            power(name, end.first, end.second, rot);
            return;
        }
    throw SchematicPlaceError(name + ": no clear rail-stub spot off " + point_text(pt));
}

int Engine::_back_side(const std::string& name, Point end) const {
    const auto same = [](Point a, Point b) {
        return std::fabs(a.first - b.first) < PIN_CLEAR && std::fabs(a.second - b.second) < PIN_CLEAR;
    };
    std::optional<Point> bend;
    for (const auto& [planned, paths] : pl.plans) if (planned == name)
        for (const auto& path : paths) for (std::size_t i = 0; i < path.size(); ++i) {
            if (!same(path[i], end)) continue;
            if (i > 0 && std::fabs(path[i - 1].first - end.first) < PIN_CLEAR && !same(path[i - 1], end))
                bend = path[i - 1];
            if (i + 1 < path.size() && std::fabs(path[i + 1].first - end.first) < PIN_CLEAR && !same(path[i + 1], end))
                bend = path[i + 1];
        }
    if (!bend) return 0;
    for (const auto& [planned, paths] : pl.plans) if (planned == name)
        for (const auto& path : paths) for (std::size_t i = 1; i < path.size(); ++i) {
            const Point a = path[i - 1], b = path[i];
            if (std::fabs(a.second - b.second) >= PIN_CLEAR || std::fabs(a.first - b.first) < PIN_CLEAR) continue;
            if (!same(a, *bend) && !same(b, *bend)) continue;
            const Point other = same(a, *bend) ? b : a;
            return other.first > end.first ? 1 : -1;
        }
    return 0;
}

Point Engine::_upright_seat(const std::string& name, Point end, bool show_value) {
    const auto& symbol = lib.get(_power_lib(name));
    const double way = net(name).net_class == "ground" ? -GRAFT_STEP : GRAFT_STEP;
    const double probe = HOOK_PROBE.value;
    const int rises = static_cast<int>(HOOK_RISE.value), reach = static_cast<int>(HOOK_REACH.value);
    const auto turn_at = [&](int rise) { return Point{end.first, py_round(end.second + rise * way, 3)}; };
    int open = 0;
    while (open < rises) {
        const Point turn = turn_at(open + 1);
        const double near = end.second + (way < 0 ? -probe : probe);
        const double lo = std::min(near, turn.second), hi = std::max(near, turn.second);
        if (!_corridor_clear_vert(end.first, end.second, turn.second, name)
            || !_vband_stem_free(end.first, lo, hi, {name})
            || !_spot_free({end.first - probe, lo, end.first + probe, hi}, 0.0))
            break;
        ++open;
    }
    const int back = _back_side(name, end);
    const std::array<int, 2> sides = back > 0 ? std::array<int, 2>{-1, 1} : std::array<int, 2>{1, -1};
    const auto beside = [&](const Box4& box) { return box.x1 < end.first - probe || box.x0 > end.first + probe; };
    for (int total = 1; total <= open + reach; ++total)
        for (int rise = 0; rise <= std::min(open, total - 1); ++rise) {
            const int step = total - rise;
            if (step > reach) continue;
            const Point turn = turn_at(rise);
            for (const int side : sides) {
                const Point seat{py_round(turn.first + side * step * GRAFT_STEP, 3), turn.second};
                const Box4 body = body_box_page(symbol, seat.first, seat.second, 0, "body", "?").bounds();
                if (!beside(body) || !_spot_free(body)) continue;
                if (show_value) {
                    const auto value = value_anchor(symbol, seat.first, seat.second, 0);
                    const Box4 text = centered_box(name, value.first, value.second);
                    if (!beside(text) || !_spot_free(text)) continue;
                }
                if (!_corridor_free(seat.second, turn.first + side * PIN_CLEAR, seat.first, {name})) continue;
                const double from = turn.first + side * probe;
                if (!_spot_free({std::min(from, seat.first), seat.second - probe,
                                 std::max(from, seat.first), seat.second + probe}, 0.0))
                    continue;
                std::vector<Point> path{end};
                if (rise > 0) path.push_back(turn);
                path.push_back(seat);
                pl.plan(name, path);
                return seat;
            }
        }
    throw RailSeatError(name + ": no spot to draw the rail symbol upright off " + point_text(end));
}

void Engine::_rail_bus(const std::string& name, const std::vector<Point>& points, const std::string& side) {
    require(!points.empty(), name + ": empty rail bus");
    const double y = py_round(points.front().second + (side == "top" ? -2.54 : 2.54), 3);
    std::vector<double> xs;
    for (const auto& p : points) { pl.plan(name, {p, {p.first, y}}); xs.push_back(p.first); }
    std::sort(xs.begin(), xs.end());
    for (std::size_t i = 1; i < xs.size(); ++i) pl.plan(name, {{xs[i - 1], y}, {xs[i], y}});
    power(name, xs[xs.size() / 2], y, _rail_rot(name, side));
}

bool Engine::_foreign_rows_clear(const Box4& box, const std::string& name, const std::set<double>& own) const {
    std::vector<double> foreign;
    for (const auto& [row, row_net] : _rail_row_net)
        if (row_net != name && !own.count(row)) foreign.push_back(row);
    for (const auto row : _sig_rows) if (!own.count(row)) foreign.push_back(row);
    return foreign_rows_clear(box, foreign, 1e-6);
}

void Engine::_fan_rail_run(const std::vector<RailPin>& run, int sign, const std::vector<Point>& rows) {
    require(!run.empty() && run.front().pin && run.front().net, "empty or invalid rail run");
    const auto& n = *run.front().net;
    const double jx = run.front().point.first + sign * std::max(3.81,
        gceil(text_wh(n.name).first / 2 + 0.7 - run.front().pin->length));
    const auto& symbol = lib.get(_power_lib(n.name));
    if (run.size() == 1) {
        fan_single_rail_run(*this, run.front(), n, jx, symbol, sign, rows);
        return;
    }
    fan_multi_rail_run(*this, run, n, jx, symbol, sign);
}

void Engine::_fan_rail_comb(const std::string& name, const std::vector<Point>& input, int sign,
                            std::size_t box_mark, const OrderedMap<std::size_t>& plan_marks) {
    require(!input.empty(), name + ": empty rail comb");
    auto points = input;
    std::stable_sort(points.begin(), points.end(),
                     [](const auto& a, const auto& b) { return a.second < b.second; });
    std::set<double> unique;
    for (const auto& pt : points) unique.insert(pt.second);
    const std::vector<double> ys(unique.begin(), unique.end());
    const double y0 = ys.front() - 2 * U, y1 = ys.back() + 2 * U;
    double edge = points.front().first + sign * 4 * U;
    for (std::size_t i = box_mark; i < pl.boxes.size(); ++i) {
        const auto& box = pl.boxes[i];
        if (box.y0 < y1 && box.y1 > y0) edge = sign < 0 ? std::min(edge, box.x0) : std::max(edge, box.x1);
    }
    for (const auto& [plan_net, paths] : pl.plans)
        for (std::size_t i = get(plan_marks, plan_net); i < paths.size(); ++i)
            for (std::size_t j = 1; j < paths[i].size(); ++j) {
                const auto& a = paths[i][j - 1];
                const auto& b = paths[i][j];
                if (std::min(a.second, b.second) < y1 && std::max(a.second, b.second) > y0)
                    edge = sign < 0 ? std::min({edge, a.first, b.first}) : std::max({edge, a.first, b.first});
            }
    const double bar_x = sign < 0 ? gfloor(edge - 2 * U) : gceil(edge + 2 * U);
    for (const auto& pt : points) pl.plan(name, {pt, {bar_x, pt.second}});
    for (std::size_t i = 1; i < ys.size(); ++i) pl.plan(name, {{bar_x, ys[i - 1]}, {bar_x, ys[i]}});
    const bool ground = net(name).net_class == "ground";
    const Point end{bar_x, py_round(ground ? ys.back() + 2 * U : ys.front() - 2 * U, 3)};
    pl.plan(name, {{bar_x, ground ? ys.back() : ys.front()}, end});
    power(name, end.first, end.second, 0);
}

std::optional<FloatChain> Engine::_local_drop_chain(const std::string& name, const std::string& ref) {
    const auto& n = net(name);
    std::vector<CircuitPinRefIr> multi_pins;
    std::set<std::string> passive_refs;
    for (const auto& p : n.pins) {
        if (has(multi, p.ref)) multi_pins.push_back(p);
        else passive_refs.insert(p.ref);
    }
    if (multi_pins.size() != 1 || multi_pins.front().ref != ref) return std::nullopt;
    auto locals = get(hang, name);
    for (const auto& p : get(pull, name)) locals.push_back(p.first);
    if (locals.size() != 1 || passive_refs != std::set<std::string>(locals.begin(), locals.end())) return std::nullopt;
    const auto& local = locals.front();
    const auto& far = required_net(net_of(local, other_pin(local, _pin_of_net(local, name))), local);
    return FloatChain{"pin", name, {{local, name, far.name}}, {}};
}

void Engine::_top_port_rise(const std::string& name, const SymbolPin& ppin, Point pt) {
    const Point end{pt.first, py_round(pt.second - sp.port_run, 3)};
    pl.plan(name, {pt, end});
    label(name, end.first, end.second, static_cast<int>(LABEL_ABOVE.value), label_shape(ppin.etype));
}

void Engine::_signal_islet_drop(const std::string& name, Point pt, const std::string& side) {
    const Point end{pt.first, py_round(pt.second + (side == "top" ? -1 : 1) * sp.port_run, 3)};
    pl.plan(name, {pt, end});
    llabel(name, end.first, end.second, 0);
    _bridge(name);
    const auto count = std::count_if(series.begin(), series.end(), [&](const auto& leg) { return touches(leg, name); });
    if (count == 1 && get(hang, name).size() + get(pull, name).size() == 1) _pin_islets.insert(name);
}

void Engine::_stack_from_pin(const FloatChain& chain, Point pt, const std::string& side, const std::string& text_side) {
    const bool down = side == "bottom";
    auto cur = pt;
    std::string current = chain.root;
    for (const auto& leg : chain.legs) {
        const auto next = _vertical_2pin(leg.ref, pt.first, cur.second, leg.a == current ? leg.a : leg.b, down, text_side);
        cur = next.first;
        current = next.second;
        _chain_mid_features(chain, current, cur);
    }
    const auto& n = net(current);
    if (rail(n)) power(current, cur.first, cur.second, (n.net_class == "power") != down ? 0 : 180);
}

void Engine::_chain_mid_features(const FloatChain& chain, const std::string& name, Point at) {
    const auto& n = net(name);
    if (rail(n)) return;
    std::vector<double> nodes{at.first};
    const auto refs = get(chain.hangs, name);
    for (std::size_t i = 0; i < refs.size(); ++i) {
        const double x = gceil(at.first + sp.cap_pitch * (i + 1));
        nodes.push_back(x);
        const auto [pt, far] = _vertical_2pin(refs[i], x, at.second, name, true);
        power(far, pt.first, pt.second);
    }
    if (n.net_class == "port") {
        const double x = gceil(nodes.back() + (nodes.size() > 1 ? 5.08 : 2.54));
        nodes.push_back(x);
        label(name, x, at.second, 0);
    } else if (nodes.size() == 1) return;
    for (std::size_t i = 1; i < nodes.size(); ++i) pl.plan(name, {{nodes[i - 1], at.second}, {nodes[i], at.second}});
}

void Engine::_chain_mid_features_left(const FloatChain& chain, const std::string& name, Point at) {
    const auto& n = net(name);
    if (rail(n)) return;
    std::vector<double> nodes{at.first};
    const auto refs = get(chain.hangs, name);
    for (std::size_t i = 0; i < refs.size(); ++i) {
        const double x = gfloor(at.first - sp.cap_pitch * (i + 1));
        nodes.push_back(x);
        const auto [pt, far] = _vertical_2pin(refs[i], x, at.second, name, true);
        power(far, pt.first, pt.second);
    }
    if (n.net_class == "port") {
        const double x = gfloor(*std::min_element(nodes.begin(), nodes.end()) - 2.54);
        nodes.push_back(x);
        label(name, x, at.second, 180);
    } else if (nodes.size() == 1) return;
    std::sort(nodes.begin(), nodes.end());
    for (std::size_t i = 1; i < nodes.size(); ++i) pl.plan(name, {{nodes[i - 1], at.second}, {nodes[i], at.second}});
}

}
