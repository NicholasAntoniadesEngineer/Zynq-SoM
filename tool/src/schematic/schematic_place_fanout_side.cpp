#include "schematic_place_fanout_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {
namespace {

using namespace fanout_detail;

struct SideFanoutState {
    std::vector<Point> rows;
    std::vector<double> handled_rows;
    std::vector<std::vector<RailPin>> runs;
    std::optional<std::string> comb;
    std::vector<Point> comb_points;
    std::vector<std::vector<RailPin>> rail_jobs;
    std::vector<Line> lines;
};

struct SideLadder {
    std::vector<std::size_t> nodes;
    Refs legs;
    bool drawn = false;
};

double line_label_length(const Line& line) {
    return line.net_class == "port" ? Engine::_glabel_len(line.net) : text_wh(line.net).first + 0.7;
}

bool line_is_labeled(const Engine& e, const std::string& ref, const Line& line) {
    return line.force_label || line.net_class == "port"
        || (line.net_class == "signal" && e._net_shared(line.net, ref)
            && (!e.trunks.contains(line.net) || has(e.shunts, ref)) && !e._series_of(line.net));
}

void collect_side_runs(Engine& e, const std::string& ref, const std::string& side,
                       const std::vector<PinAt>& items, Handled& handled,
                       SideFanoutState& state, std::set<double>& signal_rows) {
    std::vector<PinAt> unhandled;
    for (const auto& item : items) {
        require(item.pin != nullptr, "null fanout pin");
        state.rows.push_back(item.point);
        if (handled.count({ref, item.pin->number, side})) {
            state.handled_rows.push_back(item.point.second);
            const auto* n = e.net_of(ref, item.pin->number);
            if (n && signal(*n)) signal_rows.insert(py_round(item.point.second, 3));
        } else {
            unhandled.push_back(item);
        }
    }
    std::stable_sort(unhandled.begin(), unhandled.end(),
                     [](const auto& a, const auto& b) { return a.point.second < b.point.second; });
    for (const auto& item : unhandled) {
        const auto* n = e.net_of(ref, item.pin->number);
        const auto* previous = state.runs.empty() ? nullptr : state.runs.back().back().net;
        const bool adjacent = !state.runs.empty()
            && std::fabs(item.point.second - state.runs.back().back().point.second - 2.54) < 1e-6;
        if (n && previous && n->name == previous->name && (rail(*n) || adjacent))
            state.runs.back().push_back({item.pin, item.point, n});
        else
            state.runs.push_back({{item.pin, item.point, n}});
    }
}

void select_side_comb_and_rows(Engine& e, SideFanoutState& state, std::set<double>& signal_rows) {
    std::map<std::string, int> rail_counts;
    for (const auto& run : state.runs)
        if (run.front().net && rail(*run.front().net)) ++rail_counts[run.front().net->name];
    int best_count = 5;
    for (const auto& [name, count] : rail_counts) {
        if (count > best_count) {
            state.comb = name;
            best_count = count;
        }
    }
    e._rail_row_net.clear();
    for (const auto& run : state.runs) {
        for (const auto& item : run) {
            if (!item.net) continue;
            if (signal(*item.net)) signal_rows.insert(py_round(item.point.second, 3));
            else if (rail(*item.net)) e._rail_row_net[py_round(item.point.second, 3)] = item.net->name;
        }
    }
    e._sig_rows.assign(signal_rows.begin(), signal_rows.end());
}

void build_signal_line(Engine& e, const std::string& ref, const std::vector<RailPin>& run,
                       const CircuitNetIr& n, bool has_comb, std::vector<Line>& lines) {
    auto pulls = get(e.pull, n.name);
    auto hangs = get(e.hang, n.name);
    if (n.net_class == "signal" && e._net_shared(n.name, ref)
        && (!e.trunks.contains(n.name) || has(e.shunts, ref)))
        pulls.clear();
    Line line;
    line.net = n.name;
    line.pin_pt = run.front().point;
    line.net_class = n.net_class;
    line.pin_etype = run.front().pin->etype;
    if (has_comb && (!pulls.empty() || !hangs.empty())) {
        pulls.clear();
        hangs.clear();
        line.force_label = true;
    }
    for (std::size_t extra = 1; extra < pulls.size(); ++extra) e._defer({pulls[extra].first});
    for (std::size_t extra = 1; extra < hangs.size(); ++extra) e._defer({hangs[extra]});
    if (!pulls.empty() && !hangs.empty()) {
        line.attach_div = {pulls.front().first, hangs.front()};
        e.pull.erase(n.name);
        e.hang.erase(n.name);
    } else if (!pulls.empty()) {
        line.attach = pulls.front().first;
        line.attach_kind = "pull";
        e.pull.erase(n.name);
    } else if (!hangs.empty()) {
        line.attach = hangs.front();
        line.attach_kind = "hang";
        e.hang.erase(n.name);
    } else if (!has_comb) {
        line.chain = e._side_pin_chain(n.name, ref);
    }
    if (n.net_class == "signal" && n.pins.size() == 1) line.force_label = true;
    lines.push_back(std::move(line));
}

void build_side_lines(Engine& e, const std::string& ref, int sign, SideFanoutState& state) {
    for (const auto& run : state.runs) {
        const auto* n = run.front().net;
        if (!n) {
            for (const auto& item : run) e.pl.no_connects.push_back({item.point.first, item.point.second});
            continue;
        }
        if (rail(*n)) {
            if (state.comb && n->name == *state.comb)
                for (const auto& item : run) state.comb_points.push_back(item.point);
            else if (state.comb)
                state.rail_jobs.push_back(run);
            else
                e._fan_rail_run(run, sign, state.rows);
            continue;
        }
        for (std::size_t i = 1; i < run.size(); ++i) e.pl.plan(n->name, {run[i - 1].point, run[i].point});
        if (n->net_class == "signal" && run.size() > 1) {
            std::set<PinKey> members;
            for (const auto& item : run) members.emplace(ref, item.pin->number);
            if (std::all_of(n->pins.begin(), n->pins.end(),
                            [&](const auto& p) { return members.count({p.ref, p.pin}) != 0; }))
                continue;
        }
        build_signal_line(e, ref, run, *n, state.comb.has_value(), state.lines);
    }
}

int compute_hang_sign(const std::string& side, const std::vector<Line>& lines,
                      const std::vector<Point>& rows, const std::vector<double>& handled_rows,
                      std::vector<double>& attach_rows) {
    int hang_sign = side == "left" ? -1 : 1;
    std::vector<double> side_rows;
    for (const auto& line : lines) if (line.attach || line.chain) attach_rows.push_back(line.pin_pt.second);
    for (const auto& pt : rows) side_rows.push_back(pt.second);
    if (!attach_rows.empty() && side_rows.size() > 1) {
        const double first = *std::min_element(attach_rows.begin(), attach_rows.end());
        const double last = *std::max_element(attach_rows.begin(), attach_rows.end());
        const bool veto_up = std::any_of(handled_rows.begin(), handled_rows.end(),
                                         [&](double y) { return y < first - 1e-6; });
        const bool veto_down = std::any_of(handled_rows.begin(), handled_rows.end(),
                                           [&](double y) { return y > last + 1e-6; });
        const auto a = std::make_tuple(veto_up, first - *std::min_element(side_rows.begin(), side_rows.end()), -1);
        const auto b = std::make_tuple(veto_down, *std::max_element(side_rows.begin(), side_rows.end()) - last, 1);
        hang_sign = std::get<2>(std::min(a, b));
    }
    return hang_sign;
}

double compute_outer_labels(const Engine& e, const std::string& ref, const std::vector<Line>& lines,
                            std::map<std::size_t, bool>& outer) {
    std::optional<double> previous_y;
    bool previous_outer = false;
    double inner_length = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        if (!line_is_labeled(e, ref, line) || line.attach || line.attach_div || line.chain) {
            previous_y.reset();
            continue;
        }
        const bool out = previous_y && std::fabs(line.pin_pt.second - *previous_y) < GLABEL_H * TEXT_SIZE + 0.5
            && !previous_outer;
        outer[i] = out;
        previous_outer = out;
        previous_y = line.pin_pt.second;
        if (!out) inner_length = std::max(inner_length, line_label_length(line));
    }
    return inner_length;
}

void detect_side_ladders(const Engine& e, const std::string& ref, const std::vector<Line>& lines,
                         std::vector<SideLadder>& ladders, std::map<std::size_t, std::size_t>& ladder_of) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].attach || lines[i].attach_kind != "pull"
            || line_is_labeled(e, ref, lines[i]) || ladder_of.count(i))
            continue;
        SideLadder ladder;
        ladder.nodes = {i};
        ladder.legs = {*lines[i].attach};
        std::set<std::string> walked;
        bool closed = false, valid = true;
        while (valid && !closed) {
            const auto& cur = lines[ladder.nodes.back()].net;
            std::vector<Leg> next;
            for (const auto& leg : e.series) if (touches(leg, cur) && !walked.count(leg.ref)) next.push_back(leg);
            if (next.size() != 1) { valid = false; break; }
            const auto& far = next.front().a == cur ? next.front().b : next.front().a;
            const auto found = std::find_if(lines.begin(), lines.end(), [&](const Line& l) { return l.net == far; });
            if (found == lines.end() || line_is_labeled(e, ref, *found) || found->attach_div || found->chain
                || found->pin_pt.second <= lines[ladder.nodes.back()].pin_pt.second) {
                valid = false;
                break;
            }
            walked.insert(next.front().ref);
            ladder.legs.push_back(next.front().ref);
            ladder.nodes.push_back(static_cast<std::size_t>(found - lines.begin()));
            if (found->attach) {
                valid = found->attach_kind == "hang";
                const auto extra = std::count_if(e.series.begin(), e.series.end(), [&](const Leg& leg) {
                    return touches(leg, far) && !walked.count(leg.ref);
                });
                valid = valid && extra == 0;
                ladder.legs.push_back(*found->attach);
                closed = true;
            }
        }
        if (!valid || !closed) continue;
        for (const auto node : ladder.nodes) ladder_of[node] = ladders.size();
        ladders.push_back(std::move(ladder));
    }
}

bool try_place_hung_line(Engine& e, const Line& line, int sign, int hang_sign, double rank_y,
                         bool is_labeled, double& lx, Point& tap) {
    const auto [px, py] = line.pin_pt;
    const double plain_lx = lx;
    const auto saved = e._checkpoint();
    const auto [left, right] = line.chain ? e._chain_band(*line.chain, sign) : e._attach_band(line);
    const double depth = line.chain
        ? static_cast<double>(line.chain->legs.size()) * PASSIVE_SPAN + RAIL_SYMBOL_SPAN + e.sp.hang_stub : 12 * U;
    const double b0 = line.attach_div ? py - depth : hang_sign < 0 ? rank_y - depth : std::min(py, rank_y);
    const double b1 = line.attach_div ? py + depth : hang_sign < 0 ? std::max(py, rank_y) : rank_y + depth;
    if (e.sp.refine && line.attach_div) {
        bool crosses_row = false;
        for (const double row : e._sig_rows) {
            if (std::fabs(row - py) > PIN_CLEAR && row >= b0 && row <= b1) crosses_row = true;
        }
        for (const auto& [row, _] : e._rail_row_net) {
            if (std::fabs(row - py) > PIN_CLEAR && row >= b0 && row <= b1) crosses_row = true;
        }
        if (crosses_row) {
            e._defer(attachments(line));
            lx = plain_lx;
            tap = {lx, py};
            return false;
        }
    }
    double tx = is_labeled ? lx - sign * e.sp.label_tap_gap : lx;
    bool open = false;
    for (int k = 0; !open && k < SEAT_SEARCH_STEPS; ++k) {
        open = e._spot_free({tx - left, b0, tx + right, b1}, 0.0)
            && e._vband_stem_free(tx, b0, b1, {line.net})
            && e._corridor_free(py, px + sign * PIN_CLEAR, tx, {line.net});
        if (!open) tx = py_round(tx + sign * 2 * U, 3);
    }
    if (open) {
        tap = {tx, py};
        if (is_labeled) lx = tx + sign * e.sp.label_tap_gap;
        for (const auto& [a, b] : e._escape_run_legs(line.net, px, py, tap.first)) e.pl.plan(line.net, {a, b});
        if (line.attach_div) e._divider(line, tap);
        else if (line.attach) e._attach_column(line, tap, rank_y, hang_sign > 0);
        else e._attach_chain(line, tap, rank_y, hang_sign > 0, sign);
    }
    if (!open || e._fault_since(saved.mark)) {
        e._rollback(saved);
        e._defer(attachments(line));
        if (line.chain) for (const auto& leg : line.chain->legs) e._defer({leg.ref});
        lx = plain_lx;
        tap = {lx, py};
        return false;
    }
    return true;
}

double clear_side_label_x(const Engine& e, const Line& line, int sign, int rot, double lx) {
    const double py = line.pin_pt.second;
    const auto label_box = [&](double x) {
        return line.net_class == "port" ? glabel_box(line.net, x, py, rot)
                                        : llabel_box(line.net, x, py, rot);
    };
    const double clearance = default_engine_config.visual_clearance_mm;
    const Box4 init_box = label_box(lx);
    const VisualBox init_vb{init_box.x0, init_box.y0, init_box.x1, init_box.y1, "label", "label:" + line.net};
    bool hits_body = false;
    for (const auto& b : e.pl.boxes) {
        const bool pwr_val = e.sp.refine && b.kind == "value" && b.owner.rfind("#PWR", 0) == 0;
        if (b.kind != "body" && !pwr_val) continue;
        const bool tip_in = b.kind == "body" && b.x0 - PIN_CLEAR <= lx && lx <= b.x1 + PIN_CLEAR
            && b.y0 - PIN_CLEAR <= py && py <= b.y1 + PIN_CLEAR;
        if (tip_in || b.intersects(init_vb, clearance)) {
            hits_body = true;
            break;
        }
    }
    if (!hits_body) return lx;
    double cand = lx;
    for (int step = 0; step < SEAT_SEARCH_STEPS; ++step) {
        const Box4 tip{cand - TAP_STUB_MARGIN, py - TAP_STUB_MARGIN,
                       cand + TAP_STUB_MARGIN, py + TAP_STUB_MARGIN};
        if (e._spot_free(label_box(cand)) && e._spot_free(tip, 0.0)) return cand;
        cand = py_round(cand + sign * 2 * U, 3);
    }
    return lx;
}

void place_side_line(Engine& e, const std::string& ref, const std::string& side, int sign, int hang_sign,
                     double rank_y, std::size_t i, const std::vector<Line>& lines,
                     const std::map<std::size_t, bool>& outer, double inner_length,
                     std::optional<Box4>& previous_box) {
    const auto& line = lines[i];
    const auto [px, py] = line.pin_pt;
    double lx = px + sign * e.sp.port_run;
    if (outer.count(i) && outer.at(i)) lx += sign * e.gceil(inner_length + 1.27);
    if (previous_box) {
        const double len = line_label_length(line);
        const Box4 box{sign < 0 ? lx - len : lx, py - 1.45, sign < 0 ? lx : lx + len, py + 1.45};
        if (box.x0 - 0.5 < previous_box->x1 && box.x1 + 0.5 > previous_box->x0
            && box.y0 - 0.5 < previous_box->y1 && box.y1 + 0.5 > previous_box->y0) {
            const double want = (sign < 0 ? previous_box->x0 : previous_box->x1)
                + sign * (e.sp.stagger_extra + e.sp.label_tap_gap);
            lx = sign < 0 ? std::min(lx, e.gfloor(want)) : std::max(lx, e.gceil(want));
        }
    }
    const bool is_labeled = line_is_labeled(e, ref, line);
    Point tap{lx, py};
    bool hung = line.attach || line.attach_div || line.chain;
    if (hung) hung = try_place_hung_line(e, line, sign, hang_sign, rank_y, is_labeled, lx, tap);
    if (!hung && is_labeled) {
        const int rot = side == "left" ? 180 : 0;
        lx = clear_side_label_x(e, line, sign, rot, lx);
        tap = {lx, py};
    }
    if (!hung)
        for (const auto& [a, b] : e._escape_run_legs(line.net, px, py, tap.first)) e.pl.plan(line.net, {a, b});
    if (!is_labeled) {
        const auto leg = line.net_class == "signal" ? e._series_of(line.net) : std::nullopt;
        if (leg) {
            const auto& inline_part = e.part(leg->ref);
            const double clear = e.sp.refine && hung
                ? e.gceil(std::max(text_wh(inline_part.ref).first, text_wh(inline_part.value).first)) : 0.0;
            previous_box = e._series_inline(*leg, line.net, tap, sign, previous_box, clear).second;
        }
        if (line.net_class == "signal")
            e._open_stubs.push_back({line.net, leg ? Point{py_round(px + sign * U, 3), py} : tap,
                                     side == "left" ? 180 : 0});
        return;
    }
    if (tap != Point{lx, py}) e.pl.plan(line.net, {tap, {lx, py}});
    const int rot = side == "left" ? 180 : 0;
    if (line.net_class == "port") {
        e.label(line.net, lx, py, rot, label_shape(line.pin_etype));
        previous_box = glabel_box(line.net, lx, py, rot);
    } else {
        e.llabel(line.net, lx, py, rot);
        e._bridge(line.net);
        previous_box = llabel_box(line.net, lx, py, rot);
    }
}

}

void Engine::_fan_side(const std::string& ref, const std::string& side,
                       const std::vector<PinAt>& items, Handled& handled) {
    const int sign = side == "left" ? -1 : 1;
    const auto box_mark = pl.boxes.size();
    OrderedMap<std::size_t> plan_marks;
    for (const auto& [name, paths] : pl.plans) plan_marks[name] = paths.size();
    SideFanoutState state;
    std::set<double> signal_rows;
    collect_side_runs(*this, ref, side, items, handled, state, signal_rows);
    select_side_comb_and_rows(*this, state, signal_rows);
    build_side_lines(*this, ref, sign, state);
    const auto finish_rails = [&] {
        for (const auto& run : state.rail_jobs) _fan_rail_run(run, sign, state.rows);
        if (!state.comb_points.empty()) _fan_rail_comb(*state.comb, state.comb_points, sign, box_mark, plan_marks);
    };
    if (state.lines.empty()) { finish_rails(); return; }
    std::vector<double> attach_rows;
    const int hang_sign = compute_hang_sign(side, state.lines, state.rows, state.handled_rows, attach_rows);
    std::stable_sort(state.lines.begin(), state.lines.end(), [&](const auto& a, const auto& b) {
        return hang_sign > 0 ? a.pin_pt.second > b.pin_pt.second : a.pin_pt.second < b.pin_pt.second;
    });
    const double rank_row = attach_rows.empty() ? state.lines.front().pin_pt.second
        : hang_sign < 0 ? *std::min_element(attach_rows.begin(), attach_rows.end())
                        : *std::max_element(attach_rows.begin(), attach_rows.end());
    const double rank_y = rank_row + hang_sign * sp.hang_stub;
    std::map<std::size_t, bool> outer;
    const double inner_length = compute_outer_labels(*this, ref, state.lines, outer);
    std::vector<SideLadder> ladders;
    std::map<std::size_t, std::size_t> ladder_of;
    detect_side_ladders(*this, ref, state.lines, ladders, ladder_of);
    std::optional<Box4> previous_box;
    for (std::size_t i = 0; i < state.lines.size(); ++i) {
        if (const auto member = ladder_of.find(i); member != ladder_of.end()) {
            auto& ladder = ladders[member->second];
            if (!ladder.drawn) {
                std::vector<Line> nodes;
                for (const auto node : ladder.nodes) nodes.push_back(state.lines[node]);
                _divider_ladder(nodes, ladder.legs, sign);
                ladder.drawn = true;
            }
            continue;
        }
        place_side_line(*this, ref, side, sign, hang_sign, rank_y, i, state.lines, outer, inner_length, previous_box);
    }
    finish_rails();
}

}
