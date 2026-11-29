#include "schgen/route_check.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_islands.hpp"

#include <algorithm>
#include <map>
#include <numeric>
#include <optional>

namespace schgen::route {
namespace {

struct Entry {
    const Item* item = nullptr;
    Box bound;
    std::size_t index = 0;
    bool routed = false;
};

std::string where(const Item& item) {
    const Box bound = item.shape.bound();
    return std::string(kind_name(item.kind)) + (item.owner.empty() ? "" : " " + item.owner) + " at " +
           std::to_string(layout::to_mm((bound.x0 + bound.x1) / 2)) + "," + std::to_string(layout::to_mm((bound.y0 + bound.y1) / 2));
}

std::string net_name(const Board& board, int net) { return net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(net)].name; }

std::size_t root(std::vector<std::size_t>& parent, std::size_t node) {
    while (parent[node] != node) {
        parent[node] = parent[parent[node]];
        node = parent[node];
    }
    return node;
}

bool shares_layer(const Item& a, const Item& b) { return a.first <= b.last && b.first <= a.last; }

}

CheckReport verify(const Board& board, const std::vector<Item>& copper) {
    board.validate();
    CheckReport report;
    std::vector<Entry> entries;
    for (const Item& item : board.fixed) entries.push_back({&item, item.shape.bound(), entries.size(), false});
    for (const Item& item : copper) {
        if (item.first > item.last || item.last >= board.rules.layers.size() || item.net == no_net || static_cast<std::size_t>(item.net) >= board.nets.size() ||
            item.kind == ItemKind::pad || item.kind == ItemKind::keepout || item.shape.count == 0)
            throw RouteError("route: routed copper must be tracks and vias on stated nets and layers");
        entries.push_back({&item, item.shape.bound(), entries.size(), true});
        if (item.kind != ItemKind::track || item.shape.count < 2 || !board.nets[static_cast<std::size_t>(item.net)].bound) continue;
        const Point from = item.shape.core[0], to = item.shape.core[1];
        const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
        int before = board.ground_under(item.first, from);
        for (std::int64_t step = 1; step <= steps; ++step) {
            const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
            const int here = board.ground_under(item.first, at);
            if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) {
                report.splits.push_back(net_name(board, item.net) + " on " + board.rules.layers[item.first].name + " near " + std::to_string(layout::to_mm(at.x)) + ", " + std::to_string(layout::to_mm(at.y)));
                break;
            }
            before = here;
        }
    }
    std::vector<const Item*> wires;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::track || item.kind == ItemKind::via) wires.push_back(&item);
    for (const Item& item : copper) wires.push_back(&item);
    std::vector<char> sensing(wires.size(), 0);
    for (const auto& tap : board.taps) {
        std::vector<const Item*> reached, ends;
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad) continue;
            if (item.owner == tap.first) reached.push_back(&item);
            if (item.owner == tap.second) ends.push_back(&item);
        }
        if (reached.empty() || ends.empty()) continue;
        const int net = reached.front()->net;
        std::vector<char> taken(wires.size(), 0);
        bool arrived = false;
        std::string leak, joint;
        while (!reached.empty() && !arrived) {
            const Item* from = reached.back();
            reached.pop_back();
            for (const Item* end : ends)
                arrived = arrived || (from->kind != ItemKind::pad && shares_layer(*from, *end) && touching(from->shape, end->shape));
            for (std::size_t index = 0; index < wires.size(); ++index) {
                const Item& other = *wires[index];
                if (taken[index] || other.net != net || !shares_layer(*from, other) || !touching(from->shape, other.shape)) continue;
                taken[index] = 1;
                reached.push_back(&other);
                for (const Item& pad : board.fixed)
                    if (pad.kind == ItemKind::pad && pad.net == net && pad.owner != tap.first && pad.owner != tap.second && shares_layer(other, pad) && touching(other.shape, pad.shape))
                        joint = pad.owner;
                if (other.kind != ItemKind::via) continue;
                for (std::size_t layer = other.first; layer <= other.last; ++layer)
                    if (board.rules.layers[layer].meets(net, other.shape.core[0], other.shape.radius)) leak = where(other);
            }
        }
        for (std::size_t index = 0; index < wires.size(); ++index) sensing[index] = sensing[index] || (arrived && taken[index]);
        if (!arrived) report.taps.push_back(tap.first + " does not reach " + tap.second + " by tracks of its own");
        else if (!leak.empty()) report.taps.push_back(tap.first + " meets its plane at a " + leak + " before it reaches " + tap.second);
        else if (!joint.empty()) report.taps.push_back(tap.first + " touches " + joint + " of its own net before it reaches " + tap.second);
    }
    std::map<std::string, std::size_t> pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++pads_named[item.owner];
    const auto amps_of = [&](const Item& pad) {
        const auto stated = board.pin_current.find(pad.owner);
        if (stated == board.pin_current.end() || board.taps.count(pad.owner) != 0) return std::optional<double>{};
        return std::optional<double>{stated->second / static_cast<double>(pads_named[pad.owner])};
    };
    const auto planted_in = [&](const Item& pad) {
        const Point centre{(pad.shape.bound().x0 + pad.shape.bound().x1) / 2, (pad.shape.bound().y0 + pad.shape.bound().y1) / 2};
        for (std::size_t layer = pad.first; layer <= pad.last; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(centre) == pad.net) return true;
        return false;
    };
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad || pad.net == no_net || planted_in(pad)) continue;
        const std::optional<double> stated = amps_of(pad);
        if (!stated) continue;
        const double amps = std::abs(*stated);
        std::vector<const Item*> reached{&pad}, cluster;
        std::vector<char> taken(wires.size(), 0);
        while (!reached.empty()) {
            const Item* from = reached.back();
            reached.pop_back();
            for (std::size_t index = 0; index < wires.size(); ++index) {
                const Item& other = *wires[index];
                if (taken[index] || sensing[index] || other.net != pad.net || !shares_layer(*from, other) || !touching(from->shape, other.shape)) continue;
                taken[index] = 1;
                cluster.push_back(&other);
                reached.push_back(&other);
            }
        }
        const Nm narrow = std::min(pad.shape.bound().x1 - pad.shape.bound().x0, pad.shape.bound().y1 - pad.shape.bound().y0);
        for (const Item* item : cluster) {
            if (item->kind != ItemKind::track) continue;
            const std::size_t layer = item->first;
            if (board.rules.layers[layer].copper <= 0) continue;
            const Nm needed = std::min(narrow, width_for(amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size()));
            if (2 * item->shape.radius >= needed) continue;
            report.starved.push_back(pad.owner + " carries " + std::to_string(amps) + " A through a track " + std::to_string(layout::to_mm(2 * item->shape.radius)) + " mm wide where " +
                                     std::to_string(layout::to_mm(needed)) + " mm is needed, " + where(*item));
            break;
        }
    }
    std::vector<const Item*> joined;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) joined.push_back(&item);
    for (std::size_t index = 0; index < wires.size(); ++index)
        if (!sensing[index]) joined.push_back(wires[index]);
    Nm thickest = 0;
    for (const Item* item : joined) thickest = std::max(thickest, item->shape.radius);
    std::vector<std::size_t> group(joined.size()), sweep(joined.size());
    std::iota(group.begin(), group.end(), std::size_t{0});
    std::iota(sweep.begin(), sweep.end(), std::size_t{0});
    std::stable_sort(sweep.begin(), sweep.end(), [&](std::size_t a, std::size_t b) { return joined[a]->shape.bound().x0 < joined[b]->shape.bound().x0; });
    for (std::size_t first = 0; first < sweep.size(); ++first) {
        const Item& one = *joined[sweep[first]];
        const Box near = one.shape.bound();
        for (std::size_t second = first + 1; second < sweep.size(); ++second) {
            const Item& other = *joined[sweep[second]];
            const Box far = other.shape.bound();
            if (far.x0 > near.x1 + 2 * thickest + 1) break;
            if (one.net != other.net || far.y0 > near.y1 + 2 * thickest + 1 || near.y0 > far.y1 + 2 * thickest + 1 || !shares_layer(one, other) || !touching(one.shape, other.shape)) continue;
            group[root(group, sweep[first])] = root(group, sweep[second]);
        }
    }
    struct Load {
        int net = no_net;
        double amps = 0;
        std::size_t stated = 0, holes = 0;
        Nm drill = 0;
        bool planted = false;
        std::vector<std::string> pins = {};
    };
    std::map<std::size_t, Load> loads;
    std::map<int, std::size_t> stated_on;
    for (std::size_t index = 0; index < joined.size(); ++index) {
        const Item& item = *joined[index];
        Load& load = loads[root(group, index)];
        load.net = item.net;
        if (item.kind == ItemKind::pad) {
            load.planted = load.planted || planted_in(item);
            const std::optional<double> stated = amps_of(item);
            if (!stated) continue;
            load.amps += *stated;
            ++load.stated;
            ++stated_on[item.net];
            load.pins.push_back(item.owner);
            continue;
        }
        if (item.kind != ItemKind::via) continue;
        for (std::size_t layer = item.first; layer <= item.last; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(item.shape.core[0]) == item.net) {
                ++load.holes;
                load.drill = load.drill == 0 ? item.drill : std::min(load.drill, item.drill);
                break;
            }
    }
    for (const auto& entry : loads) {
        const Load& load = entry.second;
        if (load.stated == 0 || load.planted || load.stated == stated_on[load.net] ||
            std::none_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(load.net); }))
            continue;
        const Nm drill = load.drill > 0 ? load.drill : board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(load.net)].net_class].via].drill;
        const std::size_t needed = vias_for(std::abs(load.amps), drill);
        if (load.holes >= needed) continue;
        std::string pins;
        for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
        report.starved.push_back(pins + (load.pins.size() == 1 ? " carries " : " carry ") + std::to_string(std::abs(load.amps)) + " A into " + (load.pins.size() == 1 ? "its" : "their") +
                                 " plane through " + std::to_string(load.holes) + " vias where " + std::to_string(needed) + " are needed");
    }
    report.items = entries.size();
    report.nets = board.nets.size();
    Nm widest = std::max(board.rules.hole_clearance, board.rules.hole_spacing);
    for (const NetClass& entry : board.rules.classes) widest = std::max(widest, entry.clearance);
    for (const Item& item : board.fixed) widest = std::max(widest, item.clearance);
    std::vector<std::size_t> order(entries.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return entries[a].bound.x0 < entries[b].bound.x0; });
    std::vector<const Item*> drilled;
    for (const Entry& entry : entries)
        if (entry.item->kind != ItemKind::keepout && (entry.item->drill > 0 || entry.item->first != entry.item->last)) drilled.push_back(entry.item);
    std::vector<Islands> islands;
    std::vector<std::size_t> plane_base(board.rules.layers.size(), entries.size());
    std::size_t plane_nodes = 0;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        islands.emplace_back(board, layer, drilled);
        plane_base[layer] = entries.size() + plane_nodes;
        plane_nodes += islands.back().count();
    }
    std::vector<std::size_t> parent(entries.size() + plane_nodes);
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    for (const Entry& entry : entries) {
        const Item& item = *entry.item;
        if (item.kind != ItemKind::keepout && !within(item.shape, board.outline, board.rules.edge_clearance) && entry.routed)
            report.edges.push_back(where(item) + " on " + net_name(board, item.net) + " is nearer the board edge than the edge clearance");
        if (entry.routed && item.kind == ItemKind::track && board.rules.layers[item.first].kind == LayerKind::plane)
            report.strays.push_back(where(item) + " on " + net_name(board, item.net) + " is a track on the plane layer " + board.rules.layers[item.first].name);
        if (item.net == no_net || (item.kind != ItemKind::via && !(item.kind == ItemKind::pad && item.first != item.last))) continue;
        for (std::size_t layer = item.first; layer <= item.last; ++layer)
            for (const std::size_t island : islands[layer].under(item)) parent[root(parent, entry.index)] = root(parent, plane_base[layer] + island);
    }
    for (std::size_t first = 0; first < order.size(); ++first) {
        const Entry& a = entries[order[first]];
        for (std::size_t second = first + 1; second < order.size(); ++second) {
            const Entry& b = entries[order[second]];
            if (b.bound.x0 > a.bound.x1 + widest) break;
            if (b.bound.y0 > a.bound.y1 + widest || a.bound.y0 > b.bound.y1 + widest) continue;
            const Item& one = *a.item;
            const Item& other = *b.item;
            if (!a.routed && !b.routed) {
                if (one.net != no_net && one.net == other.net && shares_layer(one, other) && touching(one.shape, other.shape))
                    parent[root(parent, a.index)] = root(parent, b.index);
                continue;
            }
            if (one.drill > 0 && other.drill > 0 && !(one.net == other.net && one.shape.core[0] == other.shape.core[0]) &&
                !apart(disc(one.shape.core[0], one.drill / 2), disc(other.shape.core[0], other.drill / 2), board.rules.hole_spacing))
                report.holes.push_back(where(one) + " and " + where(other) + " have holes nearer than the hole spacing");
            if (!shares_layer(one, other)) continue;
            if (one.kind == ItemKind::keepout || other.kind == ItemKind::keepout) {
                if (one.kind != other.kind && touching(one.shape, other.shape))
                    report.keepouts.push_back(where(one.kind == ItemKind::keepout ? other : one) + " lies in the keep-out " + (one.kind == ItemKind::keepout ? one : other).owner);
                continue;
            }
            if (one.net != no_net && one.net == other.net) {
                if (touching(one.shape, other.shape)) parent[root(parent, a.index)] = root(parent, b.index);
                continue;
            }
            const std::string pair = where(one) + " on " + net_name(board, one.net) + " and " + where(other) + " on " + net_name(board, other.net);
            if (touching(one.shape, other.shape)) report.shorts.push_back(pair + " touch");
            else if (!apart(one.shape, other.shape, board.rules.between(one, other, board.nets)))
                report.clearances.push_back(pair + " are nearer than their clearance");
            else if ((one.drill > 0 && !apart(disc(one.shape.core[0], one.drill / 2), other.shape, board.rules.hole_clearance)) ||
                     (other.drill > 0 && !apart(disc(other.shape.core[0], other.drill / 2), one.shape, board.rules.hole_clearance)))
                report.holes.push_back(pair + " have a hole nearer copper than the hole clearance");
        }
    }
    std::map<int, std::vector<std::size_t>> pads;
    for (const Entry& entry : entries)
        if (entry.item->kind == ItemKind::pad && entry.item->net != no_net) pads[entry.item->net].push_back(entry.index);
    for (const auto& [net, members] : pads) {
        std::vector<std::size_t> groups;
        for (const std::size_t member : members) groups.push_back(root(parent, member));
        std::sort(groups.begin(), groups.end());
        groups.erase(std::unique(groups.begin(), groups.end()), groups.end());
        if (groups.size() == 1) ++report.joined;
        else report.opens.push_back(net_name(board, net) + " is in " + std::to_string(groups.size()) + " pieces across " + std::to_string(members.size()) + " pads");
    }
    for (const Entry& entry : entries) {
        if (!entry.routed) continue;
        const auto found = pads.find(entry.item->net);
        const bool tied = found != pads.end() && std::any_of(found->second.begin(), found->second.end(), [&](std::size_t pad) { return root(parent, pad) == root(parent, entry.index); });
        if (!tied) report.strays.push_back(where(*entry.item) + " on " + net_name(board, entry.item->net) + " reaches no pad of its net");
    }
    return report;
}

std::string CheckReport::summary() const {
    std::string out = std::string("ROUTE CHECK: ") + (ok() ? "PASS" : "FAIL") + " (" + std::to_string(items) + " copper items, " + std::to_string(joined) + " nets joined)\n";
    const auto section = [&](const char* title, const std::vector<std::string>& rows) {
        out += std::string("  ") + title + ": " + std::to_string(rows.size()) + "\n";
        for (const std::string& row : rows) out += "    " + row + "\n";
    };
    section("shorts", shorts);
    section("clearance", clearances);
    section("holes", holes);
    section("board edge", edges);
    section("keep-outs", keepouts);
    section("open nets", opens);
    section("stray copper", strays);
    section("tracks that cross a split in their reference plane", splits);
    section("pins whose copper is too little for their current", starved);
    section("sense pins not taken to the pad they sense at", taps);
    return out;
}

}
