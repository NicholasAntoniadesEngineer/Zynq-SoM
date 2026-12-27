#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {
namespace {

using namespace fanout_detail;

void handle_top_bottom_pin(Engine& e, const std::string& ref, const std::string& side, const PinAt& item,
                           const Handled& handled, TrunkMap& jobs, OrderedMap<ChainPtr>& pin_stacks,
                           std::vector<std::pair<std::string, std::vector<Point>>>& rails,
                           std::vector<PinAt>& ports,
                           std::vector<std::pair<PinAt, std::shared_ptr<Trunk>>>& rungs) {
    const auto& number = item.pin->number;
    const auto pt = item.point;
    if (handled.count({ref, number, side})) return;
    const auto* n = e.net_of(ref, number);
    if (!n) { e.pl.no_connects.push_back({pt.first, pt.second}); return; }
    if (jobs.contains(n->name)) { jobs.at(n->name)->direct.push_back({pt, side}); return; }
    if (auto rung = e._rung_of(n->name, jobs)) { rungs.push_back({item, rung}); return; }
    if (rail(*n)) {
        const bool can_merge = !rails.empty() && rails.back().first == n->name
            && (!e.sp.refine || std::fabs(pt.first - rails.back().second.back().first) <= GRAFT_STEP + PIN_CLEAR);
        if (can_merge) rails.back().second.push_back(pt);
        else rails.push_back({n->name, {pt}});
        return;
    }
    if (pin_stacks.contains(n->name)) {
        const auto chain = take(pin_stacks, n->name);
        e._stack_or_defer(*chain, pt, side);
        return;
    }
    if (n->net_class == "port" && side == "top" && !e.pull.contains(n->name) && !e.hang.contains(n->name)) {
        e._top_port_rise(n->name, *item.pin, pt);
        return;
    }
    if (n->net_class == "port") { ports.push_back(item); return; }
    if (const auto local = e._local_drop_chain(n->name, ref)) {
        e.pull.erase(n->name);
        e.hang.erase(n->name);
        e._stack_or_defer(*local, pt, side);
        return;
    }
    if (n->net_class == "signal") { e._signal_islet_drop(n->name, pt, side); return; }
    throw SchematicPlaceError(ref + "." + number + " (" + n->name + ") on the " + side
                              + " edge: no engine pattern applies");
}

void place_cell_ports_and_rungs(Engine& e, const std::string& ref, const PlacedBody& placed,
                                const std::vector<PinAt>& ports,
                                const std::vector<std::pair<PinAt, std::shared_ptr<Trunk>>>& rungs,
                                int drop_dir) {
    if (ports.empty() && rungs.empty()) return;
    double row = e.gceil(e._cell_floor(placed.body.x0 - 15.0, placed.body.x1 + 15.0) + 4 * U);
    for (const auto& item : ports) {
        e._bottom_port_drop(ref, *item.pin, item.point, row, drop_dir);
        row = e.gceil(row + 4 * U);
    }
    for (const auto& [item, trunk] : rungs) {
        const auto& n = required_net(e.net_of(ref, item.pin->number), ref);
        Refs legs;
        for (const auto& leg : e.series)
            if (touches(leg, trunk->net) && touches(leg, n.name)) legs.push_back(leg.ref);
        trunk->rungs.push_back({n.name, item.point, "bottom_far", legs, row});
        row = e.gceil(row + 4 * U);
    }
}

}

std::pair<Point, std::string> Engine::_vertical_2pin(const std::string& ref, double x, double y,
        const std::string& attach_net, bool downward, const std::string& text_side) {
    const auto& pt = part(ref);
    const auto& symbol = lib.get(pt.lib_id);
    const auto attached = _pin_of_net(ref, attach_net);
    const auto& far = required_net(net_of(ref, other_pin(ref, attached)), ref);
    const auto& p = pin(symbol, attached, pt.unit);
    double off;
    int rot;
    if (std::fabs(p.y) > 1e-6) {
        off = std::fabs(p.y);
        const bool up = p.y > 0;
        rot = downward ? (up ? 0 : 180) : (up ? 180 : 0);
    } else {
        off = std::fabs(p.x);
        const bool right = p.x > 0;
        rot = downward ? (right ? 90 : 270) : (right ? 270 : 90);
    }
    const double anchor_y = downward ? y + off : y - off;
    passive(ref, x, anchor_y, rot, text_side);
    return {{x, py_round(downward ? anchor_y + off : anchor_y - off, 3)}, far.name};
}

void Engine::_horizontal_2pin(const std::string& ref, double x, double y,
        const std::string& left_net, const std::string& text_side) {
    const auto& pt = part(ref);
    const auto& p = pin(lib.get(pt.lib_id), _pin_of_net(ref, left_net), pt.unit);
    const int rot = std::fabs(p.y) > 1e-6 ? (p.y > 0 ? 90 : 270) : (p.x < 0 ? 0 : 180);
    passive(ref, x, y, rot, text_side);
}

double Engine::_pin_overhang(const std::string& ref, const std::string& attach_net) {
    const auto& pt = part(ref);
    const auto& symbol = lib.get(pt.lib_id);
    const auto& attached = pin(symbol, _pin_of_net(ref, attach_net), pt.unit);
    const auto tip = pin_page_position(attached, 0.0, 0.0, 0);
    const auto body = body_box_page(symbol, 0.0, 0.0, 0, "body", ref, pt.unit);
    if (std::fabs(tip.second) > 1e-6) return tip.second < 0 ? tip.second - body.y0 : body.y1 - tip.second;
    return tip.first < 0 ? tip.first - body.x0 : body.x1 - tip.first;
}

PlacedBody Engine::_place_body(const std::string& ref, double ax, double ay) {
    const auto& p = part(ref);
    const int rot = get(orient, ref);
    const auto& symbol = lib.get(p.lib_id);
    const auto body = body_box_page(symbol, ax, ay, rot, "body", ref, p.unit);
    const std::size_t index = pl.parts.size();
    pl.parts.push_back({ref, p.lib_id, p.value, ax, ay, rot, p.footprint, std::nullopt, std::nullopt, p.unit});
    pl.boxes.push_back(body);
    const auto text = pin_text_boxes(symbol, pl.parts[index]);
    pl.boxes.insert(pl.boxes.end(), text.begin(), text.end());
    OrderedMap<std::vector<PinAt>> sides;
    for (const std::string side : {"left", "right", "top", "bottom"}) sides[side] = {};
    std::set<Point> seen;
    for (const auto& ppin : symbol_unit_pins(symbol, p.unit)) {
        if (ppin.hidden) continue;
        const auto pt = pin_page_position(ppin, ax, ay, rot);
        if (!seen.insert(pt).second) continue;
        sides[side_of_rotation(ppin.rotation + rot)].push_back({&ppin, pt});
    }
    _done.insert(ref);
    return {index, &symbol, body, std::move(sides)};
}

void Engine::_part_texts(std::size_t index, const VisualBox& body) {
    require(index < pl.parts.size(), "part text index is out of range");
    auto& placed = pl.parts[index];
    for (const std::string kind : {"reference", "value"}) {
        const auto& text = kind == "reference" ? placed.ref : placed.value;
        const double width = text_wh(text).first;
        const double above = body.y0 - 1.905, below = body.y1 + 2.03, ax = placed.x;
        const std::vector<double> xs{body.x1 - 2.54, ax + 7.62, body.x0 + 2.54,
                                    ax, ax - 7.62, ax + 12.7, ax - 12.7};
        std::vector<Point> candidates;
        for (int side = 0; side < 2; ++side) {
            const bool up = kind == "reference" ? side == 0 : side == 1;
            for (int row = 0; row < 6; ++row)
                for (const auto x : xs) candidates.emplace_back(x, up ? above - row * 2.54 : below + row * 2.54);
        }
        for (int row = 0; row < 3; ++row) {
            candidates.emplace_back(body.x1 + 0.8 + width / 2, placed.y + row * 2.54);
            candidates.emplace_back(body.x0 - 0.8 - width / 2, placed.y + row * 2.54);
        }
        Point position{ax, below + 18 * 2.54};
        for (const auto& candidate : candidates)
            if (_spot_free(centered_box(text, candidate.first, candidate.second))) { position = candidate; break; }
        const SchematicTextPosition pos{position.first, position.second, 0};
        if (kind == "reference") placed.ref_pos = pos;
        else placed.val_pos = pos;
        pl.boxes.push_back(visual(centered_box(text, pos.x, pos.y), kind, placed.ref));
    }
}

double Engine::_cell_floor(double x0, double x1) const {
    return cell_floor(x0, x1, _boxes(), _plan_seg_boxes());
}

void Engine::_cell(const std::string& ref, double ax, double ay, Handled& handled, TrunkMap& jobs,
                   bool defer_texts, int drop_dir) {
    const auto placed = _place_body(ref, ax, ay);
    OrderedMap<ChainPtr> pin_stacks;
    for (const auto& chain : float_chains) if (chain && chain->kind == "pin") pin_stacks[chain->root] = chain;
    for (const std::string side : {"left", "right"}) _fan_side(ref, side, placed.sides.at(side), handled);
    std::vector<PinAt> ports;
    std::vector<std::pair<PinAt, std::shared_ptr<Trunk>>> rungs;
    for (const std::string side : {"top", "bottom"}) {
        std::vector<std::pair<std::string, std::vector<Point>>> rails;
        auto pins = placed.sides.at(side);
        std::stable_sort(pins.begin(), pins.end(),
                         [](const auto& a, const auto& b) { return a.point.first < b.point.first; });
        for (const auto& item : pins)
            handle_top_bottom_pin(*this, ref, side, item, handled, jobs, pin_stacks, rails, ports, rungs);
        for (const auto& [name, points] : rails) if (points.size() > 1) _rail_bus(name, points, side);
        for (const auto& [name, points] : rails) if (points.size() == 1) _rail_stub(name, points.front(), side);
    }
    place_cell_ports_and_rungs(*this, ref, placed, ports, rungs, drop_dir);
    _graft_pending();
    if (defer_texts) _deferred_texts.emplace_back(placed.part_index, placed.body);
    else _part_texts(placed.part_index, placed.body);
}

void Engine::_bottom_port_drop(const std::string& ref, const SymbolPin& ppin, Point pt, double row, int direction) {
    const auto& name = required_net(net_of(ref, ppin.number), ref).name;
    const auto extent = _extent();
    double lx = direction < 0 ? gfloor(extent.x0 - 2 * U) : gceil(extent.x1 + 2 * U);
    pl.plan(name, {pt, {pt.first, row}});
    const auto pulls = take(pull, name);
    const auto hangs = take(hang, name);
    require(pulls.size() <= 1 && hangs.empty(),
            "net " + name + ": bottom-drop attachments beyond one pull-up — extend the engine");
    if (!pulls.empty()) {
        const double start = direction < 0 ? lx : std::max(lx, pt.first + 2 * U);
        const double tx = _lane_x(direction, row - 12 * U, row - 0.1, start);
        const Point tap{tx, row};
        lx = tx + direction * sp.label_tap_gap;
        pl.plan(name, {{pt.first, row}, tap});
        pl.plan(name, {tap, {lx, row}});
        const Point knee{tx, row - sp.hang_stub};
        pl.plan(name, {tap, knee});
        const auto [far_pt, far] = _vertical_2pin(pulls.front().first, tx, knee.second, name, false);
        power(far, far_pt.first, far_pt.second);
    } else {
        pl.plan(name, {{pt.first, row}, {lx, row}});
    }
    label(name, lx, row, direction < 0 ? 180 : 0,
          ppin.etype == "input" || ppin.etype == "output" ? ppin.etype : "bidirectional");
}

}
