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
    for (const auto& [one, other] : std::vector<std::pair<std::string, std::string>>{{"_P", "_N"}, {"_N", "_P"}, {"+", "-"}, {"-", "+"}})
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
    return (one == 'P' && other == 'N') || (one == 'N' && other == 'P') || (one == '+' && other == '-') || (one == '-' && other == '+');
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
    const auto shared = [&](const Item& one, const Item& two) -> std::optional<std::size_t> {
        for (std::size_t on = std::max(one.first, two.first); on <= std::min(one.last, two.last); ++on)
            if (board.rules.layers[on].kind == LayerKind::signal) return on;
        return std::nullopt;
    };
    const auto near_on = shared(near_one, near_two), far_on = shared(far_one, far_two);
    if (!near_on || !far_on) {
        result.why = "the two pads at one end share no signal layer";
        return result;
    }
    const bool near_drilled = near_one.first != near_one.last && near_two.first != near_two.last, far_drilled = far_one.first != far_one.last && far_two.first != far_two.last;
    const std::size_t layer = near_drilled && !far_drilled ? *far_on : *near_on, far_layer = far_drilled ? layer : *far_on;
    const auto middle = [](Point a, Point b) { return Point{(a.x + b.x) / 2, (a.y + b.y) / 2}; };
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
    const Point from = middle(tip(ends.near_first), tip(ends.near_second)), to = middle(tip(ends.far_first), tip(ends.far_second));
    const Nm reach = static_cast<Nm>(constants::pair_reach.value);
    const ViaKind& drilled = board.rules.vias[entry.via];
    const Nm apart_by = std::max(drilled.pad + entry.clearance, drilled.drill + board.rules.hole_spacing) + static_cast<Nm>(constants::pair_via_margin.value);
    const SearchResult spine = find_spine(world, setup, first, second, entry.pair_width + entry.pair_gap / 2, (apart_by + drilled.pad) / 2, drilled.drill + apart_by, layer,
                                          far_layer, from, to, reach,
                                          Point{centre_of(near_one).x - centre_of(near_two).x, centre_of(near_one).y - centre_of(near_two).y},
                                          Point{centre_of(far_one).x - centre_of(far_two).x, centre_of(far_one).y - centre_of(far_two).y});
    result.opened = spine.opened;
    if (!spine.path || spine.path->items.empty()) {
        result.why = spine.exhausted ? "search budget spent on the coupled run" : "no room for the coupled run";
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
        if (!(next == legs.back().points.back())) legs.back().points.push_back(next);
    }
    for (std::size_t index = 0; index < legs.size(); ++index)
        if (legs[index].points.size() < 2 && (index + 1 != legs.size() || index == 0)) {
            result.why = "a stretch of the coupled run between two layer changes is too short to lay";
            return result;
        }
    const bool lands_at_end = legs.back().points.size() < 2;
    const double away = static_cast<double>(entry.pair_width + entry.pair_gap) / 2;
    const std::vector<Point>& opening = legs.front().points;
    const std::vector<Point>& closing = lands_at_end ? legs[legs.size() - 2].points : legs.back().points;
    const double start_side = side_of(unit(opening[0], opening[1]), centre_of(near_one), centre_of(near_two));
    const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), centre_of(far_one), centre_of(far_two));
    if (start_side == 0 || end_side == 0 || (start_side > 0) != (end_side > 0)) {
        result.why = "the pair would have to cross itself to reach its far pads";
        return result;
    }
    const double sign = start_side > 0 ? 1 : -1;
    const std::size_t mark = world.mark();
    const auto fail = [&](const std::string& why) {
        world.rollback(mark);
        const std::size_t opened = result.opened;
        result = {};
        result.opened = opened;
        result.why = why;
        return result;
    };
    const auto lay = [&](const Item& item, std::vector<std::size_t>& items) {
        if (world.conflict(item)) return false;
        items.push_back(world.add(item));
        return true;
    };
    Point first_start, second_start, first_end, second_end;
    std::optional<std::pair<Point, Point>> landing;
    for (std::size_t index = 0; index < legs.size(); ++index) {
        const Leg& leg = legs[index];
        if (leg.points.size() < 2) {
            first_end = landing->first;
            second_end = landing->second;
            break;
        }
        const std::vector<Point> first_line = offset(leg.points, sign * away), second_line = offset(leg.points, -sign * away);
        const auto track = [&](int net, Point a, Point b) { return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, entry.pair_width / 2), 0, {}, 0}; };
        if (index == 0) {
            first_start = first_line.front();
            second_start = second_line.front();
        }
        if (landing && (!lay(track(first, landing->first, first_line.front()), result.first_items) || !lay(track(second, landing->second, second_line.front()), result.second_items)))
            return fail("the pair does not clear its neighbours where it leaves its vias");
        for (std::size_t point = 0; point + 1 < first_line.size(); ++point)
            if (!lay(track(first, first_line[point], first_line[point + 1]), result.first_items) || !lay(track(second, second_line[point], second_line[point + 1]), result.second_items))
                return fail("the two coupled tracks do not clear their neighbours");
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
            return fail("no room for the pair's two vias side by side");
        landing = std::make_pair(first_via, second_via);
        ++result.vias;
    }
    std::string stuck;
    const auto join = [&](int net, const std::vector<std::size_t>& pads, Point anchor, std::size_t on, std::vector<std::size_t>& items) {
        const SearchResult found = find_path_to(world, setup, net, pads, anchor, on);
        result.opened += found.opened;
        if (!found.path) stuck = world.item(pads.front()).owner + (found.exhausted ? " (search budget spent)" : " (walled in)");
        if (!found.path) return false;
        for (const Item& item : found.path->items) {
            if (const auto hit = world.conflict(item)) {
                stuck = world.item(pads.front()).owner + " (its track would touch " + (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner) + ")";
                return false;
            }
            items.push_back(world.add(item));
        }
        result.loose_length += found.path->length;
        return true;
    };
    if (!join(first, ends.near_first, first_start, layer, result.first_items) || !join(second, ends.near_second, second_start, layer, result.second_items) ||
        !join(first, ends.far_first, first_end, far_layer, result.first_items) || !join(second, ends.far_second, second_end, far_layer, result.second_items))
        return fail("no way from " + stuck + " to its end of the coupled run");
    result.coupled = true;
    result.coupled_length = spine.path->length;
    return result;
}

}
