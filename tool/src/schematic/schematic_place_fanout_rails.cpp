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
    const int k_limit = e.sp.refine ? SEAT_SEARCH_STEPS : 40;
    for (const bool top : {!ground, ground}) {
        const double end_y = top ? ys.front() : ys.back();
        const int rot = ground != top ? 0 : 180;
        bool seated = false;
        double jxc = jx;
        for (int k = 0; k < k_limit; ++k) {
            jxc = py_round(jx + sign * k * 2 * U, 3);
            const auto vp = value_anchor(symbol, jxc, end_y, rot);
            const auto vbox = centered_box(n.name, vp.first, vp.second);
            const auto body = body_box_page(symbol, jxc, end_y, rot, "body", "?").bounds();
            bool rows_clear = true;
            for (const auto row : e._sig_rows)
                if (!own.count(row) && ((vbox.y0 - 1e-6 < row && row < vbox.y1 + 1e-6)
                                        || (body.y0 - 1e-6 < row && row < body.y1 + 1e-6)))
                    rows_clear = false;
            const Box4 vbox_pad{vbox.x0 - PIN_CLEAR, vbox.y0 - PIN_CLEAR, vbox.x1 + PIN_CLEAR, vbox.y1 + PIN_CLEAR};
            bool ok = e._spot_free(vbox_pad) && e._spot_free(body) && rows_clear
                && e._spot_free({jxc - 0.1, ys.front() + 0.1, jxc + 0.1, ys.back() - 0.1}, 0.0);
            if (ok) for (const auto y : ys)
                if (!e._corridor_free(y, run.front().point.first + sign * 0.01, jxc, {n.name})) { ok = false; break; }
            if (!ok) continue;
            const bool clear = e._foreign_rows_clear(body, n.name, own) && e._foreign_rows_clear(vbox, n.name, own);
            if (!best || (clear && !best->clear)) best = Candidate{clear, end_y, rot, jxc};
            seated = true;
            break;
        }
        if (!seated && (!e.sp.refine || !fallback)) fallback = Candidate{false, end_y, rot, jxc};
        if (best && best->clear) break;
    }
    const auto choice = best ? *best : *fallback;
    for (const auto& item : run) e.pl.plan(n.name, {item.point, {choice.x, item.point.second}});
    for (std::size_t i = 1; i < ys.size(); ++i) e.pl.plan(n.name, {{choice.x, ys[i - 1]}, {choice.x, ys[i]}});
    e.power(n.name, choice.x, choice.end_y, choice.rotation);
}

bool crosses_sibling_pin(const Engine& e, const std::string& name, Point pt, double end_x) {
    const double lo = std::min(pt.first, end_x), hi = std::max(pt.first, end_x);
    for (const auto& placed : e.pl.parts) {
        for (const auto& ppin : symbol_unit_pins(e.lib.get(placed.lib_id), placed.unit)) {
            if (ppin.hidden) continue;
            const auto* n = e.net_of(placed.ref, ppin.number);
            if (n && n->name == name) continue;
            const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
            if (std::fabs(tip.second - pt.second) > PIN_CLEAR) continue;
            if (std::fabs(tip.first - pt.first) <= PIN_CLEAR) continue;
            if (lo - PIN_CLEAR <= tip.first && tip.first <= hi + PIN_CLEAR) return true;
        }
    }
    return false;
}

bool seals_sandwiched_pin(const Engine& e, const std::string& name, Point pt, const Box4& vbox) {
    for (const auto& placed : e.pl.parts) {
        const auto pins = symbol_unit_pins(e.lib.get(placed.lib_id), placed.unit);
        for (const auto& ppin : pins) {
            if (ppin.hidden) continue;
            const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
            if (std::fabs(tip.second - pt.second) > PIN_CLEAR) continue;
            const double dx = tip.first - pt.first;
            if (std::fabs(dx) <= PIN_CLEAR || std::fabs(dx) > GRAFT_STEP + PIN_CLEAR) continue;
            const auto* n = e.net_of(placed.ref, ppin.number);
            if (!n || n->name == name || rail(*n)) continue;
            const double far_x = tip.first + dx;
            bool has_far_foreign = false;
            for (const auto& other : pins) {
                if (other.hidden) continue;
                const auto otip = pin_page_position(other, placed.x, placed.y, placed.rotation);
                if (std::fabs(otip.second - pt.second) > PIN_CLEAR || std::fabs(otip.first - far_x) > PIN_CLEAR) continue;
                const auto* on = e.net_of(placed.ref, other.number);
                if (!on || on->name != n->name) { has_far_foreign = true; break; }
            }
            if (has_far_foreign && vbox.x0 - TAP_STUB_MARGIN <= tip.first - U
                && tip.first + U <= vbox.x1 + TAP_STUB_MARGIN)
                return true;
        }
    }
    return false;
}

bool try_rail_stub_same_net_tap(Engine& e, const std::string& name, Point pt, double sgn) {
    const double probe = HOOK_PROBE.value;
    for (const int jog_u : {1, 2, 3, 4}) {
        const double jog_y = py_round(pt.second + sgn * jog_u * U, 3);
        const double lo = std::min(pt.second, jog_y), hi = std::max(pt.second, jog_y);
        if (!e._corridor_clear_vert(pt.first, pt.second, jog_y, name)) break;
        if (hi - lo > 2 * probe && !e._vband_stem_free(pt.first, lo + probe, hi - probe, {name})) break;
        for (const auto& [planned, paths] : e.pl.plans) {
            if (planned != name) continue;
            for (const auto& path : paths) {
                for (std::size_t i = 1; i < path.size(); ++i) {
                    const auto a = path[i - 1], b = path[i];
                    if (std::fabs(a.second - jog_y) > PIN_CLEAR || std::fabs(b.second - jog_y) > PIN_CLEAR) continue;
                    if (std::min(a.first, b.first) - PIN_CLEAR <= pt.first && pt.first <= std::max(a.first, b.first) + PIN_CLEAR) {
                        e.pl.plan(name, {pt, {pt.first, jog_y}});
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool try_rail_stub_jog(Engine& e, const std::string& name, Point pt, const SymbolDef& symbol,
                       int rot, double sgn, bool avoid_siblings, bool avoid_sealing = false) {
    const double probe = HOOK_PROBE.value;
    const int max_step = SEAT_SEARCH_STEPS;
    const int max_rise = TAP_STUB_STEPS;
    for (const int jog_u : {1, 2, 3, 4, 5, 6, 8, 10, 12, 16}) {
        const double jog_y = py_round(pt.second + sgn * jog_u * U, 3);
        const double lo0 = std::min(pt.second, jog_y), hi0 = std::max(pt.second, jog_y);
        if (!e._cell_free(pt.first, jog_y, name)
            || !e._corridor_clear_vert(pt.first, pt.second, jog_y, name))
            break;
        if (hi0 - lo0 > 2 * probe) {
            if (!e._vband_stem_free(pt.first, lo0 + probe, hi0 - probe, {name})
                || !e._spot_free({pt.first - probe, lo0 + probe, pt.first + probe, hi0 - probe}, 0.0))
                break;
        }
        for (int step = 0; step <= max_step; ++step) {
            const std::array<int, 2> dirs = step == 0 ? std::array<int, 2>{1, 0} : std::array<int, 2>{1, -1};
            for (const int dir : dirs) {
                if (dir == 0) continue;
                const double end_x = py_round(pt.first + dir * step * U, 3);
                if (step > 0) {
                    if (avoid_siblings && crosses_sibling_pin(e, name, pt, end_x)) continue;
                    if (!e._cell_free(end_x, jog_y, name)
                        || !e._corridor_free(jog_y, pt.first + dir * PIN_CLEAR, end_x, {name}))
                        continue;
                    const double from = pt.first + dir * probe;
                    if (!e._spot_free({std::min(from, end_x), jog_y - probe,
                                       std::max(from, end_x), jog_y + probe}, 0.0))
                        continue;
                }
                for (int rise = 0; rise <= max_rise; ++rise) {
                    const double end_y = py_round(jog_y + sgn * rise * GRAFT_STEP, 3);
                    if (rise > 0) {
                        const double lo1 = std::min(jog_y, end_y), hi1 = std::max(jog_y, end_y);
                        if (!e._cell_free(end_x, end_y, name)
                            || !e._corridor_clear_vert(end_x, jog_y, end_y, name)
                            || !e._vband_stem_free(end_x, lo1 + probe, hi1 - probe, {name})
                            || !e._spot_free({end_x - probe, lo1 + probe, end_x + probe, hi1 - probe}, 0.0))
                            break;
                    }
                    const auto vp = value_anchor(symbol, end_x, end_y, rot);
                    const auto vbox = centered_box(name, vp.first, vp.second);
                    const auto body = body_box_page(symbol, end_x, end_y, rot, "body", "?");
                    if (avoid_sealing && seals_sandwiched_pin(e, name, pt, vbox)) continue;
                    if (!e._spot_free(vbox) || !e._spot_free(body.bounds()))
                        continue;
                    std::vector<Point> path{pt, {pt.first, jog_y}};
                    if (step > 0) path.push_back({end_x, jog_y});
                    if (rise > 0) path.push_back({end_x, end_y});
                    e.pl.plan(name, path);
                    e.power(name, end_x, end_y, rot);
                    return true;
                }
            }
        }
    }
    return false;
}

std::optional<Point> try_upright_seat_extended(Engine& e, const std::string& name, Point end,
                                               bool show_value, const SymbolDef& symbol,
                                               const std::array<int, 2>& sides, double way) {
    const double probe = HOOK_PROBE.value;
    const int reach = static_cast<int>(HOOK_REACH.value) * 2;
    const int rises = static_cast<int>(HOOK_RISE.value) * 2;
    const auto beside = [&](const Box4& box) { return box.x1 < end.first - probe || box.x0 > end.first + probe; };
    for (int step = 1; step <= reach; ++step) {
        for (const int side : sides) {
            const double seat_x = py_round(end.first + side * step * GRAFT_STEP, 3);
            if (!e._cell_free(seat_x, end.second, name)
                || !e._corridor_free(end.second, end.first + side * PIN_CLEAR, seat_x, {name}))
                continue;
            const double from = end.first + side * probe;
            if (!e._spot_free({std::min(from, seat_x), end.second - probe,
                               std::max(from, seat_x), end.second + probe}, 0.0))
                continue;
            for (const double vdir : {way, -way}) {
                for (int rise = 0; rise <= rises; ++rise) {
                    const double seat_y = py_round(end.second + rise * vdir, 3);
                    if (rise > 0) {
                        const double near = end.second + (vdir < 0 ? -probe : probe);
                        const double lo = std::min(near, seat_y), hi = std::max(near, seat_y);
                        if (!e._cell_free(seat_x, seat_y, name)
                            || !e._corridor_clear_vert(seat_x, end.second, seat_y, name)
                            || !e._vband_stem_free(seat_x, lo, hi, {name})
                            || !e._spot_free({seat_x - probe, lo, seat_x + probe, hi}, 0.0))
                            break;
                    }
                    const Point seat{seat_x, seat_y};
                    const Box4 body = body_box_page(symbol, seat.first, seat.second, 0, "body", "?").bounds();
                    if (!beside(body) || !e._spot_free(body)) continue;
                    if (show_value) {
                        const auto value = value_anchor(symbol, seat.first, seat.second, 0);
                        const Box4 text = centered_box(name, value.first, value.second);
                        if (!beside(text) || !e._spot_free(text)) continue;
                    }
                    std::vector<Point> path{end, {seat_x, end.second}};
                    if (rise > 0) path.push_back(seat);
                    e.pl.plan(name, path);
                    return seat;
                }
            }
        }
    }
    return std::nullopt;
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
            if (sp.refine && dx != 0 && crosses_sibling_pin(*this, name, pt, end.first)) continue;
            const auto vp = value_anchor(symbol, end.first, end.second, rot);
            const auto vbox = centered_box(name, vp.first, vp.second);
            if (sp.refine && seals_sandwiched_pin(*this, name, pt, vbox)) continue;
            const auto body = body_box_page(symbol, end.first, end.second, rot, "body", "?");
            const double lo = std::min(pt.second, end.second), hi = std::max(pt.second, end.second);
            bool ok = _spot_free(vbox) && _spot_free(body.bounds())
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
    const double sgn = side == "top" ? -1.0 : 1.0;
    if (sp.refine && try_rail_stub_same_net_tap(*this, name, pt, sgn)) return;
    if (sp.refine && try_rail_stub_jog(*this, name, pt, symbol, rot, sgn, true, true)) return;
    if (try_rail_stub_jog(*this, name, pt, symbol, rot, sgn, sp.refine, false)) return;
    if (sp.refine && try_rail_stub_jog(*this, name, pt, symbol, rot, sgn, false, false)) return;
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
    int prefer_back = back;
    if (sp.refine && prefer_back == 0) {
        bool right_sibling = false, left_sibling = false;
        for (const auto& placed : pl.parts) {
            for (const auto& ppin : symbol_unit_pins(lib.get(placed.lib_id), placed.unit)) {
                if (ppin.hidden) continue;
                const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
                if (std::fabs(tip.second - end.second) > GRAFT_STEP + PIN_CLEAR) continue;
                const double dx = tip.first - end.first;
                if (dx > PIN_CLEAR && dx <= 2 * GRAFT_STEP + PIN_CLEAR) right_sibling = true;
                if (dx < -PIN_CLEAR && dx >= -2 * GRAFT_STEP - PIN_CLEAR) left_sibling = true;
            }
        }
        if (right_sibling && !left_sibling) prefer_back = 1;
    }
    const std::array<int, 2> sides = prefer_back > 0 ? std::array<int, 2>{-1, 1} : std::array<int, 2>{1, -1};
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
    if (const auto seat = try_upright_seat_extended(*this, name, end, show_value, symbol, sides, way)) {
        return *seat;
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
    const double sgn = side == "top" ? -1.0 : 1.0;
    Point end{pt.first, py_round(pt.second + sgn * sp.port_run, 3)};
    std::vector<Point> stub_path{pt, end};
    int rot = 0;
    if (sp.refine) {
        bool right_sibling = false, left_sibling = false, left_half = false;
        for (const auto& placed : pl.parts) {
            for (const auto& ppin : symbol_unit_pins(lib.get(placed.lib_id), placed.unit)) {
                if (ppin.hidden) continue;
                const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
                if (std::fabs(tip.second - pt.second) > PIN_CLEAR) continue;
                const double dx = tip.first - pt.first;
                if (std::fabs(dx) < PIN_CLEAR) {
                    const auto b = body_box_page(lib.get(placed.lib_id), placed.x, placed.y, placed.rotation, "body", placed.ref, placed.unit);
                    if (pt.first < (b.x0 + b.x1) / 2) left_half = true;
                }
                if (dx > PIN_CLEAR && dx <= 2 * GRAFT_STEP + PIN_CLEAR) right_sibling = true;
                if (dx < -PIN_CLEAR && dx >= -2 * GRAFT_STEP - PIN_CLEAR) left_sibling = true;
            }
        }
        const int left_rot = static_cast<int>(LABEL_LEFT.value);
        if (left_half || (right_sibling && !left_sibling)) rot = left_rot;
        const std::array<int, 2> rots{rot, rot == 0 ? left_rot : 0};
        bool seated = false;
        for (int step = 0; step < TAP_STUB_STEPS && !seated; ++step) {
            const double cy = py_round(pt.second + sgn * (sp.port_run + step * GRAFT_STEP), 3);
            if (!_corridor_clear_vert(pt.first, pt.second, cy, name)) break;
            if (!_cell_free(pt.first, cy, name)) continue;
            for (const int cand_rot : rots) {
                if (!_spot_free(llabel_box(name, pt.first, cy, cand_rot))) continue;
                end = {pt.first, cy};
                rot = cand_rot;
                stub_path = {pt, end};
                seated = true;
                break;
            }
        }
        if (!seated)
            find_vert_l_stub_label(*this, name, pt, static_cast<int>(sgn), rot != 0 ? -1 : 1,
                                   TAP_STUB_MARGIN, end, rot, stub_path);
    }
    pl.plan(name, stub_path);
    llabel(name, end.first, end.second, rot);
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
        double x = gceil(nodes.back() + (nodes.size() > 1 ? 5.08 : 2.54));
        if (sp.refine) {
            double col_reach = 0.0;
            for (const auto& leg : chain.legs) {
                const auto& pt = part(leg.ref);
                double half = 0.0;
                for (const auto v : symbol_unit_body(lib.get(pt.lib_id), pt.unit)) half = std::max(half, std::fabs(v));
                const double tw = std::max(text_wh(leg.ref).first, text_wh(pt.value).first);
                col_reach = std::max(col_reach, half + TEXT_GAP + tw);
            }
            x = std::max(x, gceil(at.first + col_reach + U));
            for (int step = 0; step < TAP_STUB_STEPS; ++step) {
                if (_spot_free(glabel_box(name, x, at.second, 0))) break;
                x = py_round(x + GRAFT_STEP, 3);
            }
        }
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
