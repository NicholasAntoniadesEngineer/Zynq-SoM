#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {

using namespace fanout_detail;

void Engine::_bridge(const std::string& name) { pl.label_bridged.insert(name); }

bool Engine::_net_shared(const std::string& name, const std::string& ref) const {
    for (const auto& p : net(name).pins) if (p.ref != ref && has(multi, p.ref)) return true;
    return false;
}

std::optional<Leg> Engine::_series_of(const std::string& name) const {
    std::optional<Leg> result;
    for (const auto& leg : series) if (touches(leg, name)) {
        if (result) return std::nullopt;
        result = leg;
    }
    if (!result) return std::nullopt;
    const auto& far = result->a == name ? result->b : result->a;
    if (trunks.contains(far) || (!multi_nets.count(far) && net(far).net_class != "port")) return std::nullopt;
    return result;
}

namespace {

bool series_inline_spot_ok(Engine& e, const Leg& item, const std::string& name, const std::string& far,
                           Point tap, int sign, double off, double clear, double cand_shift) {
    const double clearance = default_engine_config.visual_clearance_mm;
    const double ax = tap.first + sign * (2 * U + cand_shift + clear + off);
    const auto& pt = e.part(item.ref);
    const auto& sym = e.lib.get(pt.lib_id);
    const auto& p_left = pin(sym, e._pin_of_net(item.ref, sign < 0 ? far : name), pt.unit);
    const int prot = std::fabs(p_left.y) > 1e-6 ? (p_left.y > 0 ? 90 : 270) : (p_left.x < 0 ? 0 : 180);
    const auto body = body_box_page(sym, ax, tap.second, prot, "body", item.ref, pt.unit).bounds();
    if (!e._spot_free(body, clearance)) return false;
    const double rw = text_wh(item.ref).first, vw = text_wh(pt.value).first;
    const std::string tside = sign < 0 ? "right" : "left";
    const double rx = tside == "right" ? body.x1 + TEXT_GAP + rw / 2 : body.x0 - TEXT_GAP - rw / 2;
    const double vx = tside == "right" ? body.x1 + TEXT_GAP + vw / 2 : body.x0 - TEXT_GAP - vw / 2;
    const Box4 ref_ab = centered_box(item.ref, ax, body.y0 - U);
    const Box4 val_ab = centered_box(pt.value, ax, body.y1 + U);
    const Box4 ref_sd = centered_box(item.ref, rx, tap.second - U);
    const Box4 val_sd = centered_box(pt.value, vx, tap.second + U);
    const bool ab_ok = e._spot_free(ref_ab, clearance) && e._spot_free(val_ab, clearance);
    const bool side_ok = e._spot_free(ref_sd, clearance) && e._spot_free(val_sd, clearance);
    if (!ab_ok && !side_ok) return false;
    const int lrot = sign < 0 ? 180 : 0;
    if (e.net(name).net_class == "signal") {
        const Box4 stub_lb = llabel_box(name, py_round(tap.first - sign * (e.sp.port_run - U), 3), tap.second, lrot);
        const auto hits_stub = [&](const Box4& b) {
            return b.x0 - clearance < stub_lb.x1 && b.x1 + clearance > stub_lb.x0
                && b.y0 - clearance < stub_lb.y1 && b.y1 + clearance > stub_lb.y0;
        };
        if (hits_stub(body) || hits_stub(ref_sd) || hits_stub(val_sd)) return false;
    }
    const double far_lx = py_round(ax + sign * (off + 2 * U), 3);
    const Box4 lbox = e.net(far).net_class == "port" ? glabel_box(far, far_lx, tap.second, lrot)
                                                     : llabel_box(far, far_lx, tap.second, lrot);
    return e._spot_free(lbox, clearance);
}

}

std::pair<double, Box4> Engine::_series_inline(const Leg& leg, const std::string& name,
        Point tap, int sign, std::optional<Box4> avoid, double clear) {
    const Leg item = leg;
    const auto& far = item.a == name ? item.b : item.a;
    const auto& near = pin(lib.get(part(item.ref).lib_id), _pin_of_net(item.ref, name));
    const double off = std::fabs(near.y) > 1e-6 ? std::fabs(near.y) : std::fabs(near.x);
    double shift = 0;
    if (avoid && std::fabs(tap.second - (avoid->y0 + avoid->y1) / 2) < GLABEL_H * TEXT_SIZE + 1.0) {
        const double len = net(far).net_class == "port" ? _glabel_len(far) : text_wh(far).first + 0.7;
        const double lx0 = tap.first + sign * (2 * U + 2 * off + 2 * U);
        const double b0 = sign < 0 ? lx0 - len : lx0, b1 = sign < 0 ? lx0 : lx0 + len;
        if (b0 - 0.5 < avoid->x1 && b1 + 0.5 > avoid->x0) {
            const double want = (sign < 0 ? avoid->x0 : avoid->x1) + sign * (sp.stagger_extra + sp.label_tap_gap);
            shift = gceil(std::max(0.0, (want - lx0) * sign));
        }
    }
    if (sp.refine) {
        for (int step = 0; step < SEAT_SEARCH_STEPS; ++step) {
            if (series_inline_spot_ok(*this, item, name, far, tap, sign, off, clear, shift)) break;
            shift = py_round(shift + 2 * U, 3);
        }
    }
    const double ax = tap.first + sign * (2 * U + shift + clear + off);
    _horizontal_2pin(item.ref, ax, tap.second, sign < 0 ? far : name, sign < 0 ? "right" : "left");
    const Point near_tip{py_round(sp.refine ? ax - sign * off
        : tap.first + sign * (2 * U + (clear > 0 ? shift + clear : 0.0)), 3), tap.second};
    const Point far_tip{py_round(ax + sign * off, 3), tap.second};
    pl.plan(name, {tap, near_tip});
    const double lx = py_round(far_tip.first + sign * 2 * U, 3);
    pl.plan(far, {far_tip, {lx, tap.second}});
    const int rot = sign < 0 ? 180 : 0;
    Box4 box;
    if (net(far).net_class == "port") {
        label(far, lx, tap.second, rot);
        box = glabel_box(far, lx, tap.second, rot);
    } else {
        llabel(far, lx, tap.second, rot);
        _bridge(far);
        box = llabel_box(far, lx, tap.second, rot);
    }
    const auto found = std::find_if(series.begin(), series.end(), [&](const Leg& s) {
        return s.ref == item.ref && s.a == item.a && s.b == item.b;
    });
    require(found != series.end(), item.ref + ": series leg no longer exists");
    series.erase(found);
    return {sign < 0 ? box.x0 : box.x1, box};
}

double Engine::_attach_halfw(const Line& line) {
    double width = 0;
    for (const auto& ref : attachments(line)) {
        const auto* far = net_of(ref, other_pin(ref, _pin_of_net(ref, line.net)));
        if (far) width = std::max(width, text_wh(far->name).first);
    }
    return width / 2 + 0.7;
}

std::pair<double, double> Engine::_attach_band(const Line& line) {
    const double base = _attach_halfw(line);
    double text_width = 0, half = 0;
    for (const auto& ref : attachments(line)) {
        const auto& p = part(ref);
        for (const auto v : symbol_unit_body(lib.get(p.lib_id), p.unit)) half = std::max(half, std::fabs(v));
        text_width = std::max({text_width, text_wh(ref).first, text_wh(p.value).first});
    }
    return {std::max(base, half), std::max(base, half + 0.42 + text_width)};
}

double Engine::_attach_column(const Line& line, Point tap, double rank_y, bool downward) {
    require(line.attach.has_value(), line.net + ": attachment is missing");
    pl.plan(line.net, {tap, {tap.first, rank_y}});
    const auto [far_pt, far] = _vertical_2pin(*line.attach, tap.first, rank_y, line.net, downward);
    power(far, far_pt.first, far_pt.second, _power_rot(far, downward));
    return _attach_halfw(line);
}

double Engine::_divider(const Line& line, Point tap) {
    require(line.attach_div.has_value(), line.net + ": divider is missing");
    for (const auto& [ref, downward] : std::vector<std::pair<std::string, bool>>{
            {line.attach_div->first, false}, {line.attach_div->second, true}}) {
        const auto [far_pt, far] = _vertical_2pin(ref, tap.first, tap.second, line.net, downward);
        power(far, far_pt.first, far_pt.second, _power_rot(far, downward));
    }
    return _attach_halfw(line);
}

ChainPtr Engine::_side_pin_chain(const std::string& name, const std::string& ref) const {
    const auto& n = net(name);
    if (n.net_class != "signal") return {};
    std::size_t owners = 0;
    for (const auto& p : n.pins)
        if (has(multi, p.ref) && !_path_refs.count(p.ref)) { if (p.ref != ref) return {}; ++owners; }
    if (owners != 1) return {};
    for (const auto& chain : float_chains) {
        if (!chain || chain->kind != "pin" || chain->root != name || !chain->hangs.empty()) continue;
        if (std::any_of(chain->legs.begin(), chain->legs.end(),
                        [&](const Leg& leg) { return _done.count(leg.ref) != 0; }))
            continue;
        return chain;
    }
    return {};
}

std::pair<double, double> Engine::_chain_band(const FloatChain& chain, int sign) {
    double half = 0, text = 0, tag = 0;
    for (const auto& leg : chain.legs) {
        const auto& p = part(leg.ref);
        for (const auto v : symbol_unit_body(lib.get(p.lib_id), p.unit)) half = std::max(half, std::fabs(v));
        text = std::max({text, text_wh(leg.ref).first, text_wh(p.value).first});
        for (const auto& name : {leg.a, leg.b})
            if (name != chain.root && net(name).net_class == "port") tag = std::max(tag, 2 * U + _glabel_len(name));
    }
    const double texts = half + TEXT_GAP + text;
    if (tag == 0) return {half, texts};
    return sign < 0 ? std::pair{std::max(half, tag), texts} : std::pair{texts, std::max(half, tag)};
}

void Engine::_attach_chain(const Line& line, Point tap, double rank_y, bool downward, int sign) {
    require(bool(line.chain), line.net + ": chain is missing");
    pl.plan(line.net, {tap, {tap.first, rank_y}});
    Point cur{tap.first, rank_y};
    std::string current = line.net;
    bool tagged = false;
    for (const auto& leg : line.chain->legs)
        for (const auto& name : {leg.a, leg.b})
            tagged |= name != line.net && net(name).net_class == "port";
    const std::string text_side = tagged && sign > 0 ? "left" : "right";
    for (const auto& leg : line.chain->legs) {
        const auto next = _vertical_2pin(leg.ref, tap.first, cur.second,
                                         leg.a == current ? leg.a : leg.b, downward, text_side);
        cur = next.first;
        current = next.second;
        if (sign < 0) _chain_mid_features_left(*line.chain, current, cur);
        else _chain_mid_features(*line.chain, current, cur);
    }
    require(rail(net(current)), line.net + ": side-pin chain does not end on a rail");
    power(current, cur.first, cur.second, _power_rot(current, downward));
}

void Engine::_divider_ladder(const std::vector<Line>& nodes, const Refs& legs, int sign) {
    require(nodes.size() >= 2 && legs.size() == nodes.size() + 1, "divider ladder: malformed node list");
    const std::string text_side = sign < 0 ? "left" : "right";
    double half = 0, text = 0;
    for (const auto& ref : legs) {
        const auto& p = part(ref);
        for (const auto v : symbol_unit_body(lib.get(p.lib_id), p.unit)) half = std::max(half, std::fabs(v));
        text = std::max({text, text_wh(ref).first, text_wh(p.value).first});
    }
    const double outer = half + TEXT_GAP + text;
    const double inner = static_cast<double>(nodes.size() - 1) * LADDER_JOG_PITCH + U;
    const double row = nodes.front().pin_pt.second;
    const double top = row - PASSIVE_SPAN - RAIL_SYMBOL_SPAN;
    const double bottom = row + static_cast<double>(nodes.size()) * PASSIVE_SPAN + RAIL_SYMBOL_SPAN;
    std::set<std::string> own;
    for (const auto& node : nodes) own.insert(node.net);
    double x = py_round(nodes.front().pin_pt.first + sign * (sp.port_run + inner), 3);
    bool seated = false;
    for (int k = 0; k < SEAT_SEARCH_STEPS && !seated; ++k) {
        const double xo = x + sign * outer, xi = x - sign * inner;
        seated = _spot_free({std::min(xo, xi), top, std::max(xo, xi), bottom}, 0.0)
            && _vband_stem_free(x, top, bottom, own);
        for (std::size_t i = 0; seated && i < nodes.size(); ++i)
            seated = _corridor_free(nodes[i].pin_pt.second, nodes[i].pin_pt.first + sign * PIN_CLEAR,
                                    x - sign * LADDER_JOG_PITCH * static_cast<double>(i), {nodes[i].net});
        if (!seated) x = py_round(x + sign * 2 * U, 3);
    }
    require(seated, "divider ladder " + nodes.front().net + ": no free column beside the pins");
    const auto [top_pt, top_net] = _vertical_2pin(legs.front(), x, row, nodes.front().net, false, text_side);
    power(top_net, top_pt.first, top_pt.second, _power_rot(top_net, false));
    double y = row;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        require(y > node.pin_pt.second - 1e-6, "divider ladder " + node.net + ": tap row lies below its node");
        if (std::fabs(y - node.pin_pt.second) < 1e-6) pl.plan(node.net, {node.pin_pt, {x, y}});
        else {
            const double jog = py_round(x - sign * LADDER_JOG_PITCH * static_cast<double>(i), 3);
            pl.plan(node.net, {node.pin_pt, {jog, node.pin_pt.second}, {jog, y}, {x, y}});
        }
        const auto [far_pt, far] = _vertical_2pin(legs[i + 1], x, y, node.net, true, text_side);
        if (i + 1 < nodes.size()) {
            require(far == nodes[i + 1].net,
                    legs[i + 1] + ": divider ladder leg does not reach " + nodes[i + 1].net);
            const auto found = std::find_if(series.begin(), series.end(),
                                            [&](const Leg& leg) { return leg.ref == legs[i + 1]; });
            require(found != series.end(), legs[i + 1] + ": series leg no longer exists");
            series.erase(found);
            y = far_pt.second;
        } else {
            power(far, far_pt.first, far_pt.second, _power_rot(far, true));
        }
    }
}

double Engine::_lane_x(int sign, double y0, double y1, double start) const {
    const auto result = lane_x(sign, y0, y1, start, U, 0.7, 0.3, 0.0, _boxes(), _plan_seg_boxes(), _nc_boxes(), counts);
    if (!result) throw SchematicPlaceError("no free lane found");
    return *result;
}

std::vector<Seg2> Engine::_plan_raw_segs(const std::set<std::string>& skip) const {
    std::vector<Seg2> segments;
    for (const auto& [name, paths] : pl.plans) if (!skip.count(name))
        for (const auto& path : paths) for (std::size_t i = 1; i < path.size(); ++i)
            segments.push_back({path[i - 1].first, path[i - 1].second, path[i].first, path[i].second});
    return segments;
}

std::vector<Seg2> Engine::_stem_segs(const std::set<std::string>& skip) {
    std::vector<Seg2> segments;
    for (const auto& placed : pl.parts) for (const auto& p : symbol_unit_pins(lib.get(placed.lib_id), placed.unit)) {
        if (p.hidden) continue;
        const auto* n = net_of(placed.ref, p.number);
        if (n && skip.count(n->name)) continue;
        const auto tip = pin_page_position(p, placed.x, placed.y, placed.rotation);
        const auto [dx, dy] = stem_dir(p.rotation, placed.rotation);
        segments.push_back({tip.first, tip.second,
                            py_round(tip.first + dx * p.length, 3), py_round(tip.second + dy * p.length, 3)});
    }
    return segments;
}

bool Engine::_corridor_free(double y, double xa, double xb, const std::set<std::string>& skip) {
    auto segments = _plan_raw_segs(skip);
    const auto stems = _stem_segs(skip);
    segments.insert(segments.end(), stems.begin(), stems.end());
    return corridor_free(y, xa, xb, _boxes(), segments, 0.3);
}

bool Engine::_vband_stem_free(double x, double y0, double y1, const std::set<std::string>& skip) {
    std::vector<Box4> boxes;
    for (const auto& s : _stem_segs(skip)) boxes.push_back({s.x0, s.y0, s.x1, s.y1});
    return vband_stem_free(x, y0, y1, boxes, 0.3);
}

bool Engine::_corridor_clear_vert(double x, double pin_y, double ty, const std::string& name) const {
    return corridor_clear_vert(x, pin_y, ty, _boxes(), _plan_raw_segs({name}), 0.2);
}

bool Engine::_cell_free(double x, double y, const std::string& name) {
    auto segments = _plan_raw_segs({name});
    const auto stems = _stem_segs({name});
    segments.insert(segments.end(), stems.begin(), stems.end());
    return cell_free_point(x, y, _boxes(), segments, 0.3);
}

std::vector<std::pair<Point, Point>> Engine::_escape_run_legs(const std::string& name, double px, double py, double tx) {
    std::vector<OwnedBox> owned;
    for (const auto& box : pl.boxes) owned.push_back({box.bounds(), box.owner, box.kind});
    const auto parts = _boxes();
    auto corridor_boxes = parts;
    if (sp.refine) {
        for (std::size_t i = 0; i < pl.boxes.size(); ++i) {
            if (pl.boxes[i].kind == "body" && !pl.boxes[i].rail.empty()) {
                auto& b = corridor_boxes[i];
                b = {b.x0 - PIN_CLEAR, b.y0 - PIN_CLEAR, b.x1 + PIN_CLEAR, b.y1 + PIN_CLEAR};
            }
        }
        for (const auto& placed : pl.parts) {
            for (const auto& ppin : symbol_unit_pins(lib.get(placed.lib_id), placed.unit)) {
                if (ppin.hidden) continue;
                const auto* n = net_of(placed.ref, ppin.number);
                if (n && n->name == name) continue;
                const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
                const auto [dx, dy] = stem_dir(ppin.rotation, placed.rotation);
                const double rx = py_round(tip.first + dx * ppin.length, 3);
                const double ry = py_round(tip.second + dy * ppin.length, 3);
                owned.push_back({{std::min(tip.first, rx), std::min(tip.second, ry),
                                  std::max(tip.first, rx), std::max(tip.second, ry)},
                                 placed.ref, "body"});
            }
        }
    }
    auto corridor = _plan_raw_segs({name});
    const auto stems = _stem_segs({name});
    corridor.insert(corridor.end(), stems.begin(), stems.end());
    std::vector<Box4> stem_boxes;
    for (const auto& s : stems) stem_boxes.push_back({s.x0, s.y0, s.x1, s.y1});
    return escape_run_legs(px, py, tx, U, 0.127, owned, parts, _plan_seg_boxes(), _nc_boxes(),
                           corridor_boxes, corridor, stem_boxes, 0.0, 0.3, 0.3, counts);
}

std::optional<double> Engine::_lane_in_dir(int sign, Point pt, double ty, const std::string& name) {
    const auto parts = _boxes();
    auto corridor = _plan_raw_segs({name});
    const auto stems = _stem_segs({name});
    corridor.insert(corridor.end(), stems.begin(), stems.end());
    return lane_in_dir(sign, pt.first, pt.second, ty, U, 0.7, 0.3, 0.0, 0.3, 0.01,
                       parts, _plan_seg_boxes(), _nc_boxes(), parts, corridor, counts);
}

double Engine::_escape_lane(int sign, Point pt, double ty, const std::string& name) {
    for (const int direction : {sign, -sign})
        if (const auto result = _lane_in_dir(direction, pt, ty, name)) return *result;
    throw SchematicPlaceError(name + ": no free escape lane from " + point_text(pt));
}

std::vector<Point> Engine::_escape_path(int sign, Point pt, double ty, const std::string& name) {
    for (const int direction : {sign, -sign})
        if (const auto result = _lane_in_dir(direction, pt, ty, name))
            return {pt, {*result, pt.second}, {*result, ty}};
    return _bfs_escape(pt, ty, name);
}

std::vector<Point> Engine::_bfs_escape(Point pt, double ty, const std::string& name) {
    const auto extent = _extent();
    auto segments = _plan_raw_segs({name});
    const auto stems = _stem_segs({name});
    segments.insert(segments.end(), stems.begin(), stems.end());
    const auto result = bfs_escape(pt.first, pt.second, ty, U, extent.x0, extent.y0, extent.x1, extent.y1,
                                   16.0, _boxes(), segments, 0.3, counts);
    if (!result) throw SchematicPlaceError(name + ": no free escape lane from " + point_text(pt));
    const auto bad_path = [&](const std::vector<Point>& path) {
        for (std::size_t i = 1; i < path.size(); ++i)
            if (!segment_clear_of_boxes(*this, name, path[i - 1], path[i])) return true;
        return false;
    };
    if (!sp.refine || !bad_path(*result)) return *result;
    auto guarded = _boxes();
    for (const auto& box : pl.boxes) {
        const bool guard = box.kind == "value" || box.kind == "reference" || box.kind == "label"
            || (box.kind == "body" && !box.rail.empty());
        if (guard)
            guarded.push_back({box.x0 - TAP_STUB_MARGIN, box.y0 - TAP_STUB_MARGIN,
                               box.x1 + TAP_STUB_MARGIN, box.y1 + TAP_STUB_MARGIN});
    }
    const auto wide = bfs_escape(pt.first, pt.second, ty, U, extent.x0, extent.y0, extent.x1, extent.y1,
                                 16.0, guarded, segments, 0.3, counts);
    return wide && !bad_path(*wide) ? *wide : *result;
}

}
