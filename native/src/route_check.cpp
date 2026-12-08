#include "schgen/route_check.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_search.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <optional>

namespace schgen::route {
namespace {

struct Entry {
    const Item* item = nullptr;
    Box bound;
    std::size_t index = 0;
    bool routed = false;
    bool judged() const { return routed || item->kind == ItemKind::track || item->kind == ItemKind::via; }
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

bool necked(const Item& pad, const Item& track) {
    const Box bound = pad.shape.bound();
    const Nm reach = static_cast<Nm>(constants::neck_reach.value);
    for (std::size_t end = 0; end < track.shape.count; ++end) {
        const Point at = track.shape.core[end];
        const Nm across = std::max<Nm>({0, bound.x0 - at.x, at.x - bound.x1}), down = std::max<Nm>({0, bound.y0 - at.y, at.y - bound.y1});
        if (static_cast<double>(across) * static_cast<double>(across) + static_cast<double>(down) * static_cast<double>(down) > static_cast<double>(reach) * static_cast<double>(reach)) return false;
    }
    return true;
}

std::vector<std::size_t> grouped(const std::vector<const Item*>& joined) {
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
    return group;
}

std::vector<std::vector<std::size_t>> touches(const std::vector<const Item*>& joined) {
    Nm thickest = 0;
    for (const Item* item : joined) thickest = std::max(thickest, item->shape.radius);
    std::vector<std::vector<std::size_t>> contacts(joined.size());
    std::vector<std::size_t> sweep(joined.size());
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
            contacts[sweep[first]].push_back(sweep[second]);
            contacts[sweep[second]].push_back(sweep[first]);
        }
    }
    return contacts;
}

std::optional<double> stated_amps(const Board& board, const std::map<std::string, std::size_t>& pads_named, const Item& pad) {
    const auto stated = board.pin_current.find(pad.owner);
    if (stated == board.pin_current.end() || board.taps.count(pad.owner) != 0) return std::nullopt;
    return stated->second / static_cast<double>(pads_named.at(pad.owner));
}

std::map<std::string, std::size_t> pads_by_name(const Board& board) {
    std::map<std::string, std::size_t> named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++named[item.owner];
    return named;
}

}

std::vector<ChangeShortfall> short_changes(const Board& board, const std::vector<const Item*>& items, const std::vector<std::vector<std::size_t>>& touching, const std::vector<double>& amps) {
    std::vector<std::size_t> piece(items.size());
    std::iota(piece.begin(), piece.end(), std::size_t{0});
    const auto drilled = [&](std::size_t index) { return items[index]->kind == ItemKind::via; };
    for (std::size_t index = 0; index < items.size(); ++index)
        for (const std::size_t other : touching[index])
            if (!drilled(index) && !drilled(other)) piece[root(piece, index)] = root(piece, other);
    std::vector<double> piece_amps(items.size(), 0);
    for (std::size_t index = 0; index < items.size(); ++index)
        if (!drilled(index)) {
            const std::size_t head = root(piece, index);
            piece_amps[head] = std::max(piece_amps[head], amps[index]);
        }
    std::vector<std::vector<std::size_t>> sides(items.size());
    for (std::size_t index = 0; index < items.size(); ++index)
        for (const std::size_t other : touching[index]) {
            if (drilled(index) && !drilled(other)) sides[index].push_back(root(piece, other));
            if (drilled(other) && !drilled(index)) sides[other].push_back(root(piece, index));
        }
    std::vector<std::size_t> via_touchers(items.size(), 0);
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (!drilled(index) || amps[index] <= 0 || stands_in_own_plane(board, *items[index])) continue;
        std::vector<std::size_t>& key = sides[index];
        std::sort(key.begin(), key.end());
        key.erase(std::unique(key.begin(), key.end()), key.end());
        for (const std::size_t head : key) ++via_touchers[head];
    }
    std::map<std::pair<std::size_t, std::size_t>, ChangeShortfall> changes;
    std::map<std::pair<std::size_t, std::size_t>, Nm> drills;
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (!drilled(index) || amps[index] <= 0 || stands_in_own_plane(board, *items[index])) continue;
        const std::vector<std::size_t>& key = sides[index];
        if (key.size() < 2) continue;
        const auto cap = [&](std::size_t head) { return piece_amps[head] > 0 ? piece_amps[head] : via_touchers[head] >= 2 ? amps[index] : 0.0; };
        for (std::size_t one = 0; one < key.size(); ++one)
            for (std::size_t other = one + 1; other < key.size(); ++other) {
                const double demand = std::min(amps[index], std::min(cap(key[one]), cap(key[other])));
                if (demand <= 0) continue;
                const std::pair<std::size_t, std::size_t> pair{key[one], key[other]};
                ChangeShortfall& change = changes[pair];
                change.vias.push_back(index);
                change.amps = std::max(change.amps, demand);
                const auto known = drills.find(pair);
                drills[pair] = known == drills.end() ? items[index]->drill : std::min(known->second, items[index]->drill);
            }
    }
    std::vector<ChangeShortfall> out;
    for (auto& [pair, change] : changes) {
        change.needs = vias_for(change.amps, drills.at(pair));
        if (change.vias.size() < change.needs) out.push_back(std::move(change));
    }
    return out;
}

std::vector<PourLoad> pour_loads(const Board& board, const std::vector<const Item*>& joined) {
    const std::map<std::string, std::size_t> pads_named = pads_by_name(board);
    std::vector<std::size_t> group = grouped(joined);
    struct Gathered {
        PourLoad load;
        double magnitude = 0;
    };
    std::map<std::size_t, Gathered> gathered;
    for (std::size_t index = 0; index < joined.size(); ++index) {
        const Item& item = *joined[index];
        Gathered& entry = gathered[root(group, index)];
        entry.load.net = item.net;
        if (item.kind == ItemKind::pad) {
            entry.load.pads.push_back(&item);
            if (item.first != item.last) entry.load.drills.push_back(&item);
            const std::optional<double> stated = stated_amps(board, pads_named, item);
            if (!stated) continue;
            entry.load.amps += *stated;
            entry.magnitude += std::abs(*stated);
            entry.load.pins.push_back(item.owner);
            continue;
        }
        if (item.kind == ItemKind::via) entry.load.drills.push_back(&item);
    }
    std::vector<PourLoad> out;
    for (auto& [key, entry] : gathered) {
        if (std::abs(entry.load.amps) <= entry.magnitude * static_cast<double>(entry.load.pins.size()) * std::numeric_limits<double>::epsilon()) entry.load.amps = 0;
        out.push_back(std::move(entry.load));
    }
    return out;
}

std::vector<PourFinding> judge_pours(const Board& board, std::size_t layer, const Islands& islands, const std::vector<PourLoad>& loads) {
    std::vector<PourFinding> findings;
    const Layer& on = board.rules.layers.at(layer);
    std::map<std::size_t, std::vector<const PourLoad*>> feeding, drawing;
    for (const PourLoad& load : loads) {
        if (load.amps == 0 || board.references.count(load.net) != 0) continue;
        std::set<std::size_t> touched;
        for (const Item* item : load.drills)
            if (item->first <= layer && layer <= item->last)
                for (const std::size_t island : islands.under(*item)) touched.insert(island);
        for (const std::size_t island : touched) (load.amps > 0 ? feeding : drawing)[island].push_back(&load);
    }
    std::set<std::size_t> carrying;
    for (const auto& entry : feeding) carrying.insert(entry.first);
    for (const auto& entry : drawing) carrying.insert(entry.first);
    const auto pins_of = [](const std::vector<const PourLoad*>& side) {
        std::string out;
        for (const PourLoad* load : side)
            for (const std::string& pin : load->pins) out += (out.empty() ? "" : ", ") + pin;
        return out;
    };
    const auto total = [](const std::vector<const PourLoad*>& side) {
        double sum = 0;
        for (const PourLoad* load : side) sum += std::abs(load->amps);
        return sum;
    };
    const auto drills_on = [&](const std::vector<const PourLoad*>& side) {
        std::vector<const Item*> out;
        for (const PourLoad* load : side)
            for (const Item* item : load->drills)
                if (item->first <= layer && layer <= item->last) out.push_back(item);
        return out;
    };
    for (const std::size_t island : carrying) {
        const std::vector<const PourLoad*>& feeds = feeding[island];
        const std::vector<const PourLoad*>& draws = drawing[island];
        const std::string place = net_name(board, islands.net(island)) + " on " + on.name;
        if (feeds.empty() || draws.empty()) {
            const std::vector<const PourLoad*>& side = feeds.empty() ? draws : feeds;
            PourFinding finding;
            finding.net = islands.net(island);
            finding.measured = false;
            finding.amps = total(side);
            finding.text = place + ": " + pins_of(side) + " put " + std::to_string(total(side)) + " A into this pour, which joins no pin that " +
                           (feeds.empty() ? "feeds it" : "draws from it") + ", so the copper their current crosses was not measured";
            findings.push_back(std::move(finding));
            continue;
        }
        const double fed = total(feeds), drawn = total(draws);
        const auto judge = [&](const std::vector<const PourLoad*>& from, const std::vector<const PourLoad*>& to, double amps, const std::string& who) {
            const Nm needs = width_for(amps, on.copper, layer > 0 && layer + 1 < board.rules.layers.size());
            if (needs <= islands.least()) return;
            PourFinding finding;
            finding.has = islands.width_between(island, drills_on(from), drills_on(to), needs, &finding.neck);
            if (finding.has >= needs) return;
            finding.net = islands.net(island);
            finding.amps = amps;
            finding.needs = needs;
            finding.text = place + ": " + std::to_string(amps) + " A " + who + " crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide where " +
                           std::to_string(layout::to_mm(needs)) + " mm is needed";
            findings.push_back(std::move(finding));
        };
        judge(feeds, draws, std::min(fed, drawn), "between the pins that feed it and those that draw from it");
        for (const PourLoad* feed : feeds) judge({feed}, draws, std::min(std::abs(feed->amps), drawn), "from " + pins_of({feed}));
        for (const PourLoad* draw : draws) judge(feeds, {draw}, std::min(std::abs(draw->amps), fed), "to " + pins_of({draw}));
    }
    return findings;
}

Nm carry_width(const Board& board, const Item& track, double amps) {
    const std::size_t layer = track.first;
    if (amps <= 0 || board.rules.layers[layer].copper <= 0) return 0;
    Nm needed = width_for(amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
    for (const Item& other : board.fixed)
        if (other.kind == ItemKind::pad && other.net == track.net && necked(other, track))
            needed = std::min(needed, std::min(other.shape.bound().x1 - other.shape.bound().x0, other.shape.bound().y1 - other.shape.bound().y0));
    return needed;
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
        while (!reached.empty()) {
            const Item* from = reached.back();
            reached.pop_back();
            bool hit = false;
            for (const Item* end : ends)
                hit = hit || (from->kind != ItemKind::pad && shares_layer(*from, *end) && touching(from->shape, end->shape));
            if (hit) {
                arrived = true;
                for (std::size_t index = 0; index < wires.size(); ++index) {
                    const Item& other = *wires[index];
                    if (taken[index] || other.net != net || other.kind != ItemKind::track || !shares_layer(*from, other) || !touching(from->shape, other.shape)) continue;
                    const bool in_pad = std::any_of(ends.begin(), ends.end(), [&](const Item* end) {
                        return shares_layer(other, *end) && touching(disc(other.shape.core[0], other.shape.radius), end->shape) &&
                               (other.shape.count < 2 || touching(disc(other.shape.core[1], other.shape.radius), end->shape));
                    });
                    if (other.sense || other.owner == tap.first || other.owner == planned_sense || in_pad) {
                        taken[index] = 1;
                        reached.push_back(&other);
                    }
                }
                continue;
            }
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
    const std::map<std::string, std::size_t> pads_named = pads_by_name(board);
    const auto amps_of = [&](const Item& pad) { return stated_amps(board, pads_named, pad); };
    const auto planted_in = [&](const Item& pad) {
        const Point centre{(pad.shape.bound().x0 + pad.shape.bound().x1) / 2, (pad.shape.bound().y0 + pad.shape.bound().y1) / 2};
        for (std::size_t layer = pad.first; layer <= pad.last; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(centre) == pad.net) return true;
        return false;
    };
    std::vector<const Item*> joined;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) joined.push_back(&item);
    for (std::size_t index = 0; index < wires.size(); ++index)
        if (!sensing[index]) joined.push_back(wires[index]);
    const std::vector<std::vector<std::size_t>> contacts = touches(joined);
    std::vector<char> placed(joined.size(), 0);
    for (std::size_t start = 0; start < joined.size(); ++start) {
        if (placed[start]) continue;
        std::vector<std::size_t> members{start};
        placed[start] = 1;
        for (std::size_t next = 0; next < members.size(); ++next)
            for (const std::size_t other : contacts[members[next]])
                if (!placed[other]) {
                    placed[other] = 1;
                    members.push_back(other);
                }
        if (std::none_of(members.begin(), members.end(), [&](std::size_t member) { return joined[member]->kind == ItemKind::track; })) continue;
        std::map<std::size_t, std::size_t> slot;
        for (std::size_t index = 0; index < members.size(); ++index) slot[members[index]] = index;
        std::vector<BranchNode> nodes;
        std::vector<std::vector<std::size_t>> touching(members.size());
        const Item* named = nullptr;
        double heaviest = 0;
        std::size_t stated = 0;
        for (std::size_t index = 0; index < members.size(); ++index) {
            const Item& item = *joined[members[index]];
            const auto count = pads_named.find(item.owner);
            nodes.push_back(branch_node(board, item, item.kind == ItemKind::pad && count != pads_named.end() ? count->second : 0));
            for (const std::size_t other : contacts[members[index]]) touching[index].push_back(slot.at(other));
            const double carried = std::max(nodes.back().fed, nodes.back().drawn);
            if (carried <= 0) continue;
            ++stated;
            if (carried > heaviest) {
                heaviest = carried;
                named = &item;
            }
        }
        if (named == nullptr) continue;
        const std::vector<double> amps = branch_amps(nodes, touching, BranchCluster::finished);
        const std::string who = stated > 1 ? " and the pins its tracks join carry " : " carries ";
        std::vector<std::string> rows;
        for (std::size_t index = 0; index < members.size(); ++index) {
            const Item& item = *joined[members[index]];
            if (item.kind != ItemKind::track) continue;
            const Nm needed = carry_width(board, item, amps[index]);
            if (2 * item.shape.radius >= needed) continue;
            rows.push_back(named->owner + who + std::to_string(amps[index]) + " A through a track " + std::to_string(layout::to_mm(2 * item.shape.radius)) + " mm wide where " +
                           std::to_string(layout::to_mm(needed)) + " mm is needed, " + where(item));
        }
        std::vector<const Item*> cluster;
        for (const std::size_t member : members) cluster.push_back(joined[member]);
        for (const ChangeShortfall& change : short_changes(board, cluster, touching, amps))
            rows.push_back(named->owner + who + std::to_string(change.amps) + " A from one layer to another through " + std::to_string(change.vias.size()) + " vias where " +
                           std::to_string(change.needs) + " are needed, " + where(*cluster[change.vias.front()]));
        if (rows.empty()) continue;
        std::set<std::string> inside;
        for (const Item* item : cluster)
            if (item->kind == ItemKind::pad) inside.insert(item->owner);
        std::set<std::string> apart;
        for (const Item& pad : board.fixed)
            if (pad.kind == ItemKind::pad && pad.net == named->net && inside.count(pad.owner) == 0 && amps_of(pad)) apart.insert(pad.owner);
        if (!apart.empty()) {
            std::string pins;
            for (const std::string& pin : apart) pins += (pins.empty() ? "" : ", ") + pin;
            report.starved.push_back(net_name(board, named->net) + " is joined in part: " + pins + (apart.size() == 1 ? " is" : " are") + " not joined to the copper of " + named->owner +
                                     ", so that copper is asked for the current those pins would share; the rows below follow from it");
            for (std::string& row : rows) row = "  " + row;
        }
        report.starved.insert(report.starved.end(), rows.begin(), rows.end());
    }
    std::vector<std::size_t> group = grouped(joined);
    struct Load {
        int net = no_net;
        double amps = 0;
        std::size_t stated = 0, holes = 0;
        Nm drill = 0;
        bool planted = false;
        std::vector<std::string> pins = {};
        double magnitude = 0;
        std::vector<const Item*> drills = {};
        double carried() const { return std::abs(amps) <= magnitude * static_cast<double>(pins.size()) * std::numeric_limits<double>::epsilon() ? 0.0 : amps; }
    };
    std::map<std::size_t, Load> loads;
    std::map<int, std::size_t> stated_on;
    for (std::size_t index = 0; index < joined.size(); ++index) {
        const Item& item = *joined[index];
        Load& load = loads[root(group, index)];
        load.net = item.net;
        if (item.kind == ItemKind::pad) {
            load.planted = load.planted || planted_in(item);
            if (item.first != item.last) load.drills.push_back(&item);
            const std::optional<double> stated = amps_of(item);
            if (!stated) continue;
            load.amps += *stated;
            load.magnitude += std::abs(*stated);
            ++load.stated;
            ++stated_on[item.net];
            load.pins.push_back(item.owner);
            continue;
        }
        if (item.kind != ItemKind::via) continue;
        load.drills.push_back(&item);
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
        const std::size_t needed = vias_for(std::abs(load.carried()), drill);
        if (load.holes >= needed) continue;
        std::string pins;
        for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
        report.starved.push_back(pins + (load.pins.size() == 1 ? " carries " : " carry ") + std::to_string(std::abs(load.carried())) + " A into " + (load.pins.size() == 1 ? "its" : "their") +
                                 " plane through " + std::to_string(load.holes) + " vias where " + std::to_string(needed) + " are needed");
    }
    report.capped = board.rules.pad_vias;
    for (const Item& item : copper) {
        if (item.kind != ItemKind::via) continue;
        for (const Item& pad : board.fixed)
            if (in_own_pad(item, pad)) {
                report.padded.push_back(where(item) + " on " + net_name(board, item.net) + " in " + pad.owner);
                break;
            }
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
    const std::vector<PourLoad> poured = pour_loads(board, joined);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.copper <= 0 || on.regions.empty()) continue;
        for (const PourFinding& finding : judge_pours(board, layer, islands[layer], poured)) report.pours.push_back(finding.text);
    }
    std::vector<std::size_t> parent(entries.size() + plane_nodes);
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    for (const Entry& entry : entries) {
        const Item& item = *entry.item;
        if (item.kind != ItemKind::keepout && !within(item.shape, board.outline, board.rules.edge_clearance) && entry.judged())
            report.edges.push_back(where(item) + " on " + net_name(board, item.net) + " is nearer the board edge than the edge clearance");
        if (entry.judged() && item.kind == ItemKind::track && board.rules.layers[item.first].kind == LayerKind::plane)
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
            if (!a.judged() && !b.judged()) {
                if (one.net != no_net && one.net == other.net && shares_layer(one, other) && touching(one.shape, other.shape))
                    parent[root(parent, a.index)] = root(parent, b.index);
                continue;
            }
            if (one.drill > 0 && other.drill > 0 && !(one.net == other.net && one.shape.core[0] == other.shape.core[0]) &&
                !apart(disc(one.shape.core[0], one.drill / 2), disc(other.shape.core[0], other.drill / 2), board.rules.hole_spacing))
                report.holes.push_back(where(one) + " and " + where(other) + " have holes nearer than the hole spacing");
            if (!shares_layer(one, other)) continue;
            if (one.kind == ItemKind::keepout || other.kind == ItemKind::keepout) {
                if (one.kind != other.kind && touching(one.shape, other.shape)) {
                    const Item& ko = one.kind == ItemKind::keepout ? one : other;
                    const Item& cu = one.kind == ItemKind::keepout ? other : one;
                    if (!board.iso_allows(ko.owner, cu.net))
                        report.keepouts.push_back(where(cu) + " lies in the keep-out " + ko.owner);
                }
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
        if (!entry.judged()) continue;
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
    section("pours too narrow for the current they carry, or not measured", pours);
    section(capped ? "vias standing in a pad of their own net, which the fabricator fills and caps" : "vias standing in a pad of their own net, where the fabricator does not fill and cap them",
            padded);
    return out;
}

}
