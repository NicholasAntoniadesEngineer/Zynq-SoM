#include "schgen/route_pair.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route {
namespace {

struct Spot {
    double x = 0, y = 0;
};

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

Spot unit(Point from, Point to) {
    const double length = length_of(from, to);
    return {static_cast<double>(to.x - from.x) / length, static_cast<double>(to.y - from.y) / length};
}

double side_of(Spot heading, Point first, Point second) {
    return heading.x * static_cast<double>(first.y - second.y) - heading.y * static_cast<double>(first.x - second.x);
}

std::vector<Point> offset(const std::vector<Point>& spine, double by) {
    std::vector<Point> out;
    for (std::size_t index = 0; index < spine.size(); ++index) {
        const Spot before = index == 0 ? unit(spine[0], spine[1]) : unit(spine[index - 1], spine[index]);
        const Spot after = index + 1 == spine.size() ? before : unit(spine[index], spine[index + 1]);
        const Spot first{-before.y, before.x}, second{-after.y, after.x};
        const double scale = by / (1 + first.x * second.x + first.y * second.y);
        out.push_back({spine[index].x + static_cast<Nm>(std::llround((first.x + second.x) * scale)), spine[index].y + static_cast<Nm>(std::llround((first.y + second.y) * scale))});
    }
    return out;
}

bool ends_with(const std::string& text, const std::string& tail) {
    return text.size() > tail.size() && text.compare(text.size() - tail.size(), std::string::npos, tail) == 0;
}

}

std::optional<std::string> pair_partner(const std::string& name) {
    for (const auto& [one, other] : std::vector<std::pair<std::string, std::string>>{{"_P", "_N"}, {"_N", "_P"}, {"+", "-"}, {"-", "+"}, {"_DP", "_DM"}, {"_DM", "_DP"}})
        if (ends_with(name, one)) return name.substr(0, name.size() - one.size()) + other;
    return std::nullopt;
}

bool pair_names(const std::string& first, const std::string& second) {
    if (first.size() != second.size()) return false;
    std::size_t differing = first.size();
    for (std::size_t index = 0; index < first.size(); ++index) {
        if (first[index] == second[index]) continue;
        if (differing != first.size()) return false;
        differing = index;
    }
    if (differing == first.size()) return false;
    const char one = first[differing], other = second[differing];
    for (const auto& [plus, minus] : {std::make_pair('P', 'N'), std::make_pair('+', '-'), std::make_pair('P', 'M')})
        if ((one == plus && other == minus) || (one == minus && other == plus)) return true;
    return false;
}

void even_out(World& world, const NetClass& entry, Nm most, PairResult& result, bool first_short_at_near) {
    const double limit = static_cast<double>(most);
    double gap = result.first_length - result.second_length;
    if (limit <= 0 || std::abs(gap) <= limit) return;
    const bool lengthen_first = gap < 0;
    const std::size_t slot = lengthen_first ? 0 : 1;
    std::vector<std::size_t>& items = lengthen_first ? result.first_items : result.second_items;
    double& length = lengthen_first ? result.first_length : result.second_length;
    const bool from_near = lengthen_first == first_short_at_near;
    const double height = static_cast<double>(entry.pair_gap), flat = constants::pair_flat.value * static_cast<double>(entry.pair_width);
    const double gain = 2 * height * (std::sqrt(2.0) - 1), stride = 2 * height + 2 * flat;
    for (std::size_t step = 0; step < result.runs.size() && std::abs(gap) > limit / 2; ++step) {
        const std::array<std::size_t, 2>& run = result.runs[from_near ? step : result.runs.size() - 1 - step];
        const Item straight = world.item(run[slot]);
        const Item& partner = world.item(run[1 - slot]);
        const Point from = straight.shape.core[from_near ? 0 : 1], to = straight.shape.core[from_near ? 1 : 0];
        const double span = length_of(from, to);
        if (span < flat + stride) continue;
        const double along_x = static_cast<double>(to.x - from.x) / span, along_y = static_cast<double>(to.y - from.y) / span;
        double out_x = -along_y, out_y = along_x;
        const Point beside = partner.shape.core[0];
        if (out_x * static_cast<double>(from.x - beside.x) + out_y * static_cast<double>(from.y - beside.y) < 0) {
            out_x = -out_x;
            out_y = -out_y;
        }
        const auto at = [&](double along, double out) {
            return Point{from.x + static_cast<Nm>(std::llround(along_x * along + out_x * out)), from.y + static_cast<Nm>(std::llround(along_y * along + out_y * out))};
        };
        const double owed = std::abs(gap) - limit / 2;
        const std::size_t wanted = static_cast<std::size_t>(std::ceil(owed / gain));
        for (std::size_t count = std::min(wanted, static_cast<std::size_t>((span - flat) / stride)); count > 0; --count) {
            const double rise = std::min(height, owed / (static_cast<double>(count) * 2 * (std::sqrt(2.0) - 1)));
            std::vector<Point> line{from};
            for (std::size_t bump = 0; bump < count; ++bump) {
                const double start = flat + static_cast<double>(bump) * stride;
                line.push_back(at(start, 0));
                line.push_back(at(start + rise, rise));
                line.push_back(at(start + rise + flat, rise));
                line.push_back(at(start + 2 * rise + flat, 0));
            }
            line.push_back(to);
            const std::size_t mark = world.mark();
            world.remove(run[slot]);
            std::vector<std::size_t> laid;
            double total = 0;
            bool clear = true;
            for (std::size_t point = 0; clear && point + 1 < line.size(); ++point) {
                if (line[point].x == line[point + 1].x && line[point].y == line[point + 1].y) continue;
                const Item piece{ItemKind::track, straight.net, straight.first, straight.last, capsule(line[point], line[point + 1], straight.shape.radius), 0, {}, 0};
                clear = !world.conflict(piece);
                if (!clear) break;
                laid.push_back(world.add(piece));
                total += length_of(line[point], line[point + 1]);
            }
            if (!clear) {
                world.rollback(mark);
                continue;
            }
            const auto place = std::find(items.begin(), items.end(), run[slot]);
            const std::size_t where = static_cast<std::size_t>(place - items.begin());
            items.erase(place);
            items.insert(items.begin() + static_cast<std::ptrdiff_t>(where), laid.begin(), laid.end());
            length += total - span;
            gap += lengthen_first ? total - span : span - total;
            result.bumps += count;
            break;
        }
    }
}

PairResult route_pair(World& world, const SearchSetup& setup, int first, int second, const PairEnds& ends) {
    PairResult result;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(first)].net_class];
    if (entry.pair_width <= 0 || entry.pair_gap <= 0) {
        result.why = "its class states no pair width and gap";
        return result;
    }
    const Item& near_one = world.item(ends.near_first.front());
    const Item& near_two = world.item(ends.near_second.front());
    const Item& far_one = world.item(ends.far_first.front());
    const Item& far_two = world.item(ends.far_second.front());
    const auto reached = [&](const Item& one, const Item& two) {
        std::vector<std::size_t> layers;
        for (std::size_t on = std::max(one.first, two.first); on <= std::min(one.last, two.last); ++on)
            if (board.routable(first, on)) layers.push_back(on);
        return layers;
    };
    const std::vector<std::size_t> near_layers = reached(near_one, near_two), far_layers = reached(far_one, far_two);
    if (near_layers.empty() || far_layers.empty()) {
        result.why = "the two pads at one end share no signal layer";
        return result;
    }
    const auto tip = [&](const std::vector<std::size_t>& items) {
        const Point pad = centre_of(world.item(items.front()));
        Point best = pad;
        for (const std::size_t id : items) {
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track) continue;
            for (std::size_t corner = 0; corner < item.shape.count; ++corner)
                if (length_of(pad, item.shape.core[corner]) > length_of(pad, best)) best = item.shape.core[corner];
        }
        return best;
    };
    const PairTips tips{tip(ends.near_first), tip(ends.near_second), tip(ends.far_first), tip(ends.far_second)};
    const auto gate_of = [&](const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items) {
        PairGate gate;
        const auto lane_of = [&](int net, const std::vector<std::size_t>& items) -> const Lane* {
            for (const Lane& lane : setup.lanes)
                if (lane.net == net && std::find(items.begin(), items.end(), lane.stub) != items.end()) return &lane;
            return nullptr;
        };
        const Lane* one = lane_of(first, first_items);
        const Lane* two = lane_of(second, second_items);
        if (one == nullptr || two == nullptr || one->layer != two->layer) return gate;
        const auto outer_of = [](const Lane& lane) {
            return Point{lane.mouth.x == lane.box.x0 ? lane.box.x1 : lane.mouth.x == lane.box.x1 ? lane.box.x0 : lane.mouth.x,
                         lane.mouth.y == lane.box.y0 ? lane.box.y1 : lane.mouth.y == lane.box.y1 ? lane.box.y0 : lane.mouth.y};
        };
        const auto sign = [](Nm value) { return value > 0 ? Nm{1} : value < 0 ? Nm{-1} : Nm{0}; };
        const Point one_out = outer_of(*one), two_out = outer_of(*two);
        const Point way{sign(one_out.x - one->mouth.x), sign(one_out.y - one->mouth.y)};
        if (way.x != sign(two_out.x - two->mouth.x) || way.y != sign(two_out.y - two->mouth.y) || (way.x != 0) == (way.y != 0)) return gate;
        const Point first_pad = centre_of(world.item(first_items.front())), second_pad = centre_of(world.item(second_items.front()));
        const Shape between = capsule(first_pad, second_pad, 0);
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::pad && item.net != first && item.net != second && item.first <= one->layer && one->layer <= item.last && touching(between, item.shape)) return gate;
        gate.held = true;
        const Point mouth{(one_out.x + two_out.x) / 2 + way.x * setup.pitch, (one_out.y + two_out.y) / 2 + way.y * setup.pitch};
        const double spent = length_of({(first_pad.x + second_pad.x) / 2, (first_pad.y + second_pad.y) / 2}, mouth);
        const Nm past = static_cast<Nm>(std::llround(std::clamp(constants::breakout_reach.value - spent, 0.0, constants::pair_reach.value)));
        gate.inner = {(one->mouth.x + two->mouth.x) / 2, (one->mouth.y + two->mouth.y) / 2};
        gate.outer = {mouth.x + way.x * past, mouth.y + way.y * past};
        const auto stretched = [&](Box box) {
            if (way.x != 0) {
                box.x0 = std::min(box.x0, gate.outer.x);
                box.x1 = std::max(box.x1, gate.outer.x);
            } else {
                box.y0 = std::min(box.y0, gate.outer.y);
                box.y1 = std::max(box.y1, gate.outer.y);
            }
            return box;
        };
        gate.first_lane = stretched(one->box);
        gate.second_lane = stretched(two->box);
        return gate;
    };
    const PairGate near_gate = gate_of(ends.near_first, ends.near_second), far_gate = gate_of(ends.far_first, ends.far_second);
    const Nm reach = static_cast<Nm>(constants::pair_reach.value);
    const ViaKind& drilled = board.rules.vias[entry.via];
    const Nm apart_by = std::max(drilled.pad + entry.clearance, drilled.drill + board.rules.hole_spacing) + static_cast<Nm>(constants::pair_via_margin.value);
    PairShape shape;
    shape.partner = second;
    shape.half = entry.pair_width + entry.pair_gap / 2;
    shape.track_half = entry.pair_width / 2;
    shape.offset = (entry.pair_width + entry.pair_gap) / 2;
    shape.via_half = (apart_by + drilled.pad) / 2;
    shape.via_drill = drilled.drill + apart_by;
    shape.via_apart = apart_by;
    shape.via_run = drilled.pad + entry.clearance;
    const SearchResult spine = find_spine(world, setup, first, shape, near_layers, far_layers, tips, near_gate, far_gate, reach);
    result.opened = spine.opened;
    if (!spine.path || spine.path->items.empty()) {
        result.why = spine.exhausted ? "search budget spent on the coupled run" : "no room for the coupled run" + (spine.note.empty() ? std::string() : " (" + spine.note + ")");
        return result;
    }
    struct Leg {
        std::size_t layer = 0;
        std::vector<Point> points;
    };
    std::vector<Leg> legs;
    for (const Item& item : spine.path->items) {
        if (item.kind == ItemKind::via) {
            legs.push_back({});
            continue;
        }
        if (legs.empty() || legs.back().points.empty()) {
            if (legs.empty()) legs.push_back({});
            legs.back().layer = item.first;
            legs.back().points.push_back(item.shape.core[0]);
        }
        const Point next = item.shape.core[item.shape.count > 1 ? 1 : 0];
        std::vector<Point>& points = legs.back().points;
        if (next == points.back()) continue;
        if (points.size() > 1) {
            const Point before = points[points.size() - 2], last = points.back();
            const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
            const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
            if (turn == 0 && ahead > 0) {
                points.back() = next;
                continue;
            }
        }
        points.push_back(next);
    }
    for (std::size_t index = 0; index < legs.size(); ++index)
        if (legs[index].points.size() < 2) {
            result.why = "a stretch of the coupled run between two layer changes is too short to lay";
            return result;
        }
    const double away = static_cast<double>(entry.pair_width + entry.pair_gap) / 2;
    const std::vector<Point>& opening = legs.front().points;
    const std::vector<Point>& closing = legs.back().points;
    std::vector<double> signs(legs.size(), 0);
    signs[0] = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second) > 0 ? 1 : -1;
    for (std::size_t index = 1; index < legs.size(); ++index) {
        signs[index] = signs[index - 1];
        const std::vector<Point>& before = legs[index - 1].points;
        const Spot in = unit(before[before.size() - 2], before.back()), out = unit(legs[index].points[0], legs[index].points[1]);
        if (in.x * out.x + in.y * out.y < 0) signs[index] = -signs[index];
    }
    const double start_side = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second);
    const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), tips.far_first, tips.far_second);
    const double closing_sign = signs.back();
    if (start_side == 0 || end_side == 0 || (closing_sign > 0) != (end_side > 0)) {
        result.why = "the pair would have to cross itself to reach its far pads";
        return result;
    }
    const std::size_t mark = world.mark();
    const auto fail = [&](const std::string& why) {
        world.rollback(mark);
        const std::size_t opened = result.opened;
        result = {};
        result.opened = opened;
        result.why = why;
        return result;
    };
    std::string blocked;
    const auto lay = [&](const Item& item, std::vector<std::size_t>& items) {
        if (const auto hit = world.conflict(item)) {
            const Box at = item.shape.bound();
            blocked = std::string(" (") + kind_name(item.kind) + " at " + std::to_string(layout::to_mm((at.x0 + at.x1) / 2)) + "," + std::to_string(layout::to_mm((at.y0 + at.y1) / 2)) +
                      " on " + board.rules.layers[item.first].name + " against " +
                      (hit->edge ? std::string("the board edge")
                                 : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " +
                                       (world.item(hit->item).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(hit->item).net)].name) +
                                       " at " + std::to_string(layout::to_mm(centre_of(world.item(hit->item)).x)) + "," + std::to_string(layout::to_mm(centre_of(world.item(hit->item)).y))) +
                      ")";
            return false;
        }
        items.push_back(world.add(item));
        return true;
    };
    Point first_start, second_start, first_end, second_end;
    std::optional<std::pair<Point, Point>> landing;
    for (std::size_t index = 0; index < legs.size(); ++index) {
        const Leg& leg = legs[index];
        const double sign = signs[index];
        const std::vector<Point> first_line = offset(leg.points, sign * away), second_line = offset(leg.points, -sign * away);
        const auto track = [&](int net, Point a, Point b) { return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, entry.pair_width / 2), 0, {}, 0}; };
        if (index == 0) {
            first_start = first_line.front();
            second_start = second_line.front();
        }
        if (landing && (!lay(track(first, landing->first, first_line.front()), result.first_items) || !lay(track(second, landing->second, second_line.front()), result.second_items)))
            return fail("the pair does not clear its neighbours where it leaves its vias" + blocked);
        for (std::size_t point = 0; point + 1 < first_line.size(); ++point) {
            if (!lay(track(first, first_line[point], first_line[point + 1]), result.first_items) || !lay(track(second, second_line[point], second_line[point + 1]), result.second_items))
                return fail("the two coupled tracks do not clear their neighbours" + blocked);
            result.runs.push_back({result.first_items.back(), result.second_items.back()});
        }
        first_end = first_line.back();
        second_end = second_line.back();
        if (index + 1 == legs.size()) break;
        const Spot heading = unit(leg.points[leg.points.size() - 2], leg.points.back());
        const double half = sign * static_cast<double>(apart_by) / 2;
        const Point hub = leg.points.back();
        const Point first_via{hub.x + static_cast<Nm>(std::llround(-heading.y * half)), hub.y + static_cast<Nm>(std::llround(heading.x * half))};
        const Point second_via{hub.x - static_cast<Nm>(std::llround(-heading.y * half)), hub.y - static_cast<Nm>(std::llround(heading.x * half))};
        if (!lay(track(first, first_line.back(), first_via), result.first_items) || !lay(track(second, second_line.back(), second_via), result.second_items) ||
            !lay(via(board, first, first_via), result.first_items) || !lay(via(board, second, second_via), result.second_items))
            return fail("no room for the pair's two vias side by side" + blocked);
        landing = std::make_pair(first_via, second_via);
        ++result.vias;
    }
    std::string stuck;
    std::vector<double> joined;
    SearchSetup own = setup;
    own.lanes.erase(std::remove_if(own.lanes.begin(), own.lanes.end(), [&](const Lane& lane) { return lane.net == first || lane.net == second; }), own.lanes.end());
    const auto join = [&](int net, const std::vector<std::size_t>& pads, Point anchor, std::size_t on, std::vector<std::size_t>& items) {
        const SearchResult found = find_path_to(world, own, net, pads, anchor, on);
        result.opened += found.opened;
        if (!found.path)
            stuck = world.item(pads.front()).owner + (found.exhausted ? " (search budget spent)" : " (walled in)") + " to " + std::to_string(layout::to_mm(anchor.x)) + "," +
                    std::to_string(layout::to_mm(anchor.y)) + " on " + board.rules.layers[on].name;
        if (!found.path) return false;
        for (const Item& item : found.path->items) {
            if (const auto hit = world.conflict(item)) {
                stuck = world.item(pads.front()).owner + " (its track would touch " + (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner) + ")";
                return false;
            }
            items.push_back(world.add(item));
        }
        result.loose_length += found.path->length;
        joined.push_back(found.path->length);
        return true;
    };
    const std::size_t layer = legs.front().layer, far_layer = legs.back().layer;
    if (!join(first, ends.near_first, first_start, layer, result.first_items) || !join(second, ends.near_second, second_start, layer, result.second_items) ||
        !join(first, ends.far_first, first_end, far_layer, result.first_items) || !join(second, ends.far_second, second_end, far_layer, result.second_items))
        return fail("no way from " + stuck + ", its end of the coupled run");
    const auto copper_length = [&](const std::vector<std::size_t>& laid, const std::vector<std::size_t>& near_end, const std::vector<std::size_t>& far_end) {
        double total = 0;
        for (const std::vector<std::size_t>* group : {&laid, &near_end, &far_end})
            for (const std::size_t id : *group) {
                const Item& item = world.item(id);
                if (item.kind == ItemKind::track && item.shape.count > 1) total += length_of(item.shape.core[0], item.shape.core[1]);
            }
        return total;
    };
    result.first_length = copper_length(result.first_items, ends.near_first, ends.far_first);
    result.second_length = copper_length(result.second_items, ends.near_second, ends.far_second);
    result.coupled = true;
    result.coupled_length = spine.path->length;
    result.skew_before = std::abs(result.first_length - result.second_length);
    even_out(world, entry, board.skew_of(first, second), result, joined[0] - joined[1] <= joined[2] - joined[3]);
    return result;
}

}
