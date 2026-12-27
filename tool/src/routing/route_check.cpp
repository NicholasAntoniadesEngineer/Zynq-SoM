#include "schgen/route_check.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_search.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>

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

void touches_and_group(const std::vector<const Item*>& joined,
                       std::vector<std::vector<std::size_t>>* contacts_out,
                       std::vector<std::size_t>* group_out) {
    Nm thickest = 0;
    std::vector<Box> bounds;
    bounds.reserve(joined.size());
    for (const Item* item : joined) {
        thickest = std::max(thickest, item->shape.radius);
        bounds.push_back(item->shape.bound());
    }
    if (contacts_out != nullptr) contacts_out->assign(joined.size(), {});
    if (group_out != nullptr) {
        group_out->resize(joined.size());
        std::iota(group_out->begin(), group_out->end(), std::size_t{0});
    }
    std::vector<std::size_t> sweep(joined.size());
    std::iota(sweep.begin(), sweep.end(), std::size_t{0});
    std::stable_sort(sweep.begin(), sweep.end(), [&](std::size_t a, std::size_t b) { return bounds[a].x0 < bounds[b].x0; });
    const Nm margin = 2 * thickest + 1;
    for (std::size_t first = 0; first < sweep.size(); ++first) {
        const std::size_t fi = sweep[first];
        const Item& one = *joined[fi];
        const Box& near = bounds[fi];
        for (std::size_t second = first + 1; second < sweep.size(); ++second) {
            const std::size_t si = sweep[second];
            const Box& far = bounds[si];
            if (far.x0 > near.x1 + margin) break;
            const Item& other = *joined[si];
            if (one.net != other.net || far.y0 > near.y1 + margin || near.y0 > far.y1 + margin ||
                !shares_layer(one, other) || !touching(one.shape, other.shape))
                continue;
            if (contacts_out != nullptr) {
                (*contacts_out)[fi].push_back(si);
                (*contacts_out)[si].push_back(fi);
            }
            if (group_out != nullptr) (*group_out)[root(*group_out, fi)] = root(*group_out, si);
        }
    }
}

std::vector<std::size_t> grouped(const std::vector<const Item*>& joined) {
    std::vector<std::size_t> group;
    touches_and_group(joined, nullptr, &group);
    return group;
}

int ground_under_fast(const Board& board, const std::vector<std::optional<std::size_t>>& ref_of,
                      const std::vector<PlaneGrid>& planes, const std::vector<std::uint8_t>& has_grid,
                      std::size_t layer, Point at) {
    if (layer >= ref_of.size() || !ref_of[layer]) return 0;
    const std::size_t plane = *ref_of[layer];
    const Layer& under = board.rules.layers[plane];
    if (under.regions.empty()) return 0;
    for (const Box& box : under.voids)
        if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return 0;
    const std::optional<std::size_t> region =
        has_grid[plane] ? under.pour_at(at, &planes[plane]) : under.region_at(at);
    return region ? static_cast<int>(*region) + 1 : -1;
}

bool seg_uniform_in_plane(const Board& board, const std::vector<std::optional<std::size_t>>& ref_of,
                          const std::vector<PlaneGrid>& planes, const std::vector<std::uint8_t>& has_grid,
                          std::size_t layer, Point from, Point to, int region_id) {
    if (region_id <= 0 || layer >= ref_of.size() || !ref_of[layer]) return false;
    const std::size_t plane = *ref_of[layer];
    if (!has_grid[plane]) return false;
    const Layer& under = board.rules.layers[plane];
    const Box box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    for (const Box& v : under.voids)
        if (!(box.x1 < v.x0 || box.x0 > v.x1 || box.y1 < v.y0 || box.y0 > v.y1)) return false;
    return planes[plane].uniform_region(under, box, static_cast<std::int32_t>(region_id - 1));
}

bool boxes_disjoint_check(const Box& a, const Box& b) {
    return a.x1 < b.x0 || b.x1 < a.x0 || a.y1 < b.y0 || b.y1 < a.y0;
}

bool boxes_apart_check(const Box& a, const Box& b, Nm gap) {
    return gap >= 0 && (a.x1 + gap <= b.x0 || b.x1 + gap <= a.x0 || a.y1 + gap <= b.y0 || b.y1 + gap <= a.y0);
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

std::vector<PourLoad> pour_loads_from_group(const Board& board, const std::vector<const Item*>& joined,
                                            std::vector<std::size_t>& group) {
    const std::map<std::string, std::size_t> pads_named = pads_by_name(board);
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
    out.reserve(gathered.size());
    for (auto& [key, entry] : gathered) {
        if (std::abs(entry.load.amps) <=
            entry.magnitude * static_cast<double>(entry.load.pins.size()) * std::numeric_limits<double>::epsilon())
            entry.load.amps = 0;
        out.push_back(std::move(entry.load));
    }
    return out;
}

double point_box_distance(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1}));
    const double down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return std::sqrt(across * across + down * down);
}

double min_distance_to_boxes(Point at, const std::vector<Box>& boxes) {
    double best = std::numeric_limits<double>::infinity();
    for (const Box& box : boxes) best = std::min(best, point_box_distance(at, box));
    return best;
}

std::vector<Box> side_boxes(const std::vector<const PourLoad*>& side) {
    std::vector<Box> out;
    for (const PourLoad* load : side) {
        const std::vector<const Item*>& items = load->pads.empty() ? load->drills : load->pads;
        for (const Item* item : items) out.push_back(item->shape.bound());
    }
    return out;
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
    std::vector<std::size_t> group = grouped(joined);
    return pour_loads_from_group(board, joined, group);
}

std::vector<PourFinding> judge_pours(const Board& board, std::size_t layer, const Islands& islands, const std::vector<PourLoad>& loads) {
    return judge_pours(board, layer, islands, loads, {});
}

std::vector<PourFinding> judge_pours(const Board& board, std::size_t layer, const Islands& islands, const std::vector<PourLoad>& loads, const std::map<int, double>& shares) {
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
        const auto share_it = shares.find(islands.net(island));
        const auto judge = [&](const std::vector<const PourLoad*>& from, const std::vector<const PourLoad*>& to, double amps, const std::string& who) {
            const Nm full = width_for(amps, on.copper, layer > 0 && layer + 1 < board.rules.layers.size());
            const Nm needs = (share_it != shares.end() && share_it->second < 1.0)
                                 ? static_cast<Nm>(std::ceil(static_cast<double>(full) * std::max(0.0, share_it->second)))
                                 : full;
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

std::vector<PourFinding> judge_pours_stack(const Board& board, const std::vector<std::size_t>& layers, const std::vector<const Islands*>& islands, const std::vector<PourLoad>& loads, const std::vector<const Item*>& drilled) {
    std::vector<PourFinding> findings;
    if (layers.empty() || layers.size() != islands.size()) return findings;
    std::vector<std::size_t> valid_slots;
    for (std::size_t slot = 0; slot < layers.size(); ++slot) {
        if (islands[slot] == nullptr || layers[slot] >= board.rules.layers.size()) continue;
        if (board.rules.layers[layers[slot]].copper <= 0) continue;
        valid_slots.push_back(slot);
    }
    if (valid_slots.empty()) return findings;
    std::map<int, std::vector<std::size_t>> net_slots;
    for (const PourLoad& load : loads) {
        if (load.net == no_net || load.amps == 0 || board.references.count(load.net) != 0) continue;
        if (net_slots.count(load.net) != 0) continue;
        std::vector<std::size_t> slots;
        for (const std::size_t slot : valid_slots)
            if (board.rules.layers[layers[slot]].carries(load.net)) slots.push_back(slot);
        net_slots.emplace(load.net, std::move(slots));
    }
    for (const std::size_t slot : valid_slots) {
        std::vector<PourLoad> single_loads;
        for (const PourLoad& load : loads) {
            const auto found = net_slots.find(load.net);
            if (found != net_slots.end() && found->second.size() == 1 && found->second.front() == slot) single_loads.push_back(load);
        }
        if (single_loads.empty()) continue;
        for (PourFinding& finding : judge_pours(board, layers[slot], *islands[slot], single_loads)) findings.push_back(std::move(finding));
    }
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
    const double eps = constants::split_ratio_eps.value;
    for (const auto& net_entry : net_slots) {
        const int net = net_entry.first;
        const std::vector<std::size_t>& slots = net_entry.second;
        if (slots.size() < 2) continue;
        struct Node {
            std::size_t slot = 0, island = 0;
        };
        std::vector<Node> nodes;
        std::map<std::pair<std::size_t, std::size_t>, std::size_t> node_of;
        for (const std::size_t slot : slots)
            for (std::size_t u = 0; u < islands[slot]->count(); ++u) {
                if (islands[slot]->net(u) != net) continue;
                node_of[{slot, u}] = nodes.size();
                nodes.push_back({slot, u});
            }
        if (nodes.empty()) continue;
        std::vector<std::size_t> uf(nodes.size());
        std::iota(uf.begin(), uf.end(), std::size_t{0});
        struct ViaInfo {
            const Item* item = nullptr;
            double credit = 0;
            std::vector<std::size_t> hit_nodes;
        };
        std::map<const Item*, double> via_load_amps;
        for (const PourLoad& load : loads) {
            if (load.net != net || load.amps == 0) continue;
            std::size_t via_count = 0;
            for (const Item* d : load.drills)
                if (d->kind == ItemKind::via) ++via_count;
            if (via_count == 0) continue;
            const double per_via = std::abs(load.amps) / static_cast<double>(via_count);
            for (const Item* d : load.drills)
                if (d->kind == ItemKind::via) via_load_amps[d] += per_via;
        }
        std::vector<ViaInfo> vias;
        for (const Item* d : drilled) {
            if (d->net != net) continue;
            std::vector<std::size_t> hit;
            for (const std::size_t slot : slots) {
                const std::size_t layer = layers[slot];
                if (d->first > layer || layer > d->last) continue;
                for (const std::size_t u : islands[slot]->under(*d)) {
                    const auto it = node_of.find({slot, u});
                    if (it != node_of.end()) hit.push_back(it->second);
                }
            }
            std::sort(hit.begin(), hit.end());
            hit.erase(std::unique(hit.begin(), hit.end()), hit.end());
            for (std::size_t i = 1; i < hit.size(); ++i) uf[root(uf, hit[0])] = root(uf, hit[i]);
            if (d->kind == ItemKind::via && !hit.empty()) {
                const double rating = d->drill > 0 ? via_amps(d->drill) : 0.0;
                const auto used = via_load_amps.find(d);
                const double credit = used == via_load_amps.end() ? rating : std::max(0.0, rating - used->second);
                vias.push_back({d, credit, std::move(hit)});
            }
        }
        std::map<std::size_t, std::vector<std::size_t>> comps;
        for (std::size_t idx = 0; idx < nodes.size(); ++idx) comps[root(uf, idx)].push_back(idx);
        for (const auto& [comp_root, comp_nodes] : comps) {
            std::set<std::size_t> comp_node_set(comp_nodes.begin(), comp_nodes.end());
            std::map<std::size_t, std::vector<std::size_t>> slot_islands;
            for (const std::size_t idx : comp_nodes) slot_islands[nodes[idx].slot].push_back(nodes[idx].island);
            std::vector<const PourLoad*> feeds, draws;
            for (const PourLoad& load : loads) {
                if (load.net != net || load.amps == 0) continue;
                bool touches_comp = false;
                for (const Item* d : load.drills) {
                    for (const auto& [slot, u_list] : slot_islands) {
                        const std::size_t layer = layers[slot];
                        if (d->first > layer || layer > d->last) continue;
                        for (const std::size_t u : islands[slot]->under(*d)) {
                            const auto it = node_of.find({slot, u});
                            if (it != node_of.end() && comp_node_set.count(it->second) != 0) {
                                touches_comp = true;
                                break;
                            }
                        }
                        if (touches_comp) break;
                    }
                    if (touches_comp) break;
                }
                if (touches_comp) (load.amps > 0 ? feeds : draws).push_back(&load);
            }
            if (feeds.empty() && draws.empty()) continue;
            std::string layer_names;
            for (const auto& [slot, u_list] : slot_islands)
                layer_names += (layer_names.empty() ? "" : " + ") + board.rules.layers[layers[slot]].name;
            const std::string place = net_name(board, net) + " on " + layer_names;
            if (feeds.empty() || draws.empty()) {
                const std::vector<const PourLoad*>& side = feeds.empty() ? draws : feeds;
                PourFinding finding;
                finding.net = net;
                finding.measured = false;
                finding.amps = total(side);
                finding.text = place + ": " + pins_of(side) + " put " + std::to_string(total(side)) + " A into this pour, which joins no pin that " +
                               (feeds.empty() ? "feeds it" : "draws from it") + ", so the copper their current crosses was not measured";
                findings.push_back(std::move(finding));
                continue;
            }
            struct InterVia {
                const Item* item = nullptr;
                double credit = 0;
                std::vector<std::size_t> comp_slots;
                std::set<std::pair<std::size_t, std::size_t>> hit_pairs;
            };
            std::vector<InterVia> inter_vias;
            for (const ViaInfo& v : vias) {
                std::set<std::size_t> touched_slots;
                std::set<std::pair<std::size_t, std::size_t>> hit_pairs;
                for (const std::size_t idx : v.hit_nodes) {
                    if (comp_node_set.count(idx) == 0) continue;
                    touched_slots.insert(nodes[idx].slot);
                    hit_pairs.emplace(nodes[idx].slot, nodes[idx].island);
                }
                if (touched_slots.size() < 2) continue;
                inter_vias.push_back({v.item, v.credit, std::vector<std::size_t>(touched_slots.begin(), touched_slots.end()), std::move(hit_pairs)});
            }
            const double fed = total(feeds), drawn = total(draws);
            const auto judge = [&](const std::vector<const PourLoad*>& from, const std::vector<const PourLoad*>& to, double amps, const std::string& who) {
                std::map<std::size_t, Nm> needs_by_slot;
                bool all_tiny = true;
                for (const auto& [slot, u_list] : slot_islands) {
                    const std::size_t layer = layers[slot];
                    const Layer& on = board.rules.layers[layer];
                    const Nm need = width_for(amps, on.copper, layer > 0 && layer + 1 < board.rules.layers.size());
                    needs_by_slot[slot] = need;
                    if (need > islands[slot]->least()) all_tiny = false;
                }
                if (all_tiny) return;
                const std::vector<Box> from_boxes = side_boxes(from);
                const std::vector<Box> to_boxes = side_boxes(to);
                std::vector<char> via_is_src(inter_vias.size(), 0);
                for (std::size_t vi = 0; vi < inter_vias.size(); ++vi) {
                    const Point at = inter_vias[vi].item->shape.core[0];
                    via_is_src[vi] = min_distance_to_boxes(at, from_boxes) <= min_distance_to_boxes(at, to_boxes) ? 1 : 0;
                }
                std::map<std::size_t, double> r_cu;
                std::map<std::size_t, bool> has_direct_from, has_direct_to;
                std::map<std::size_t, std::vector<Point>> slot_neck;
                for (const auto& [slot, u_list] : slot_islands) {
                    const std::size_t layer = layers[slot];
                    const Nm need = needs_by_slot[slot];
                    Nm width_sum = 0;
                    bool any_from = false, any_to = false, direct_from_only = true, direct_to_only = true;
                    for (const std::size_t u : u_list) {
                        std::vector<const Item*> src, snk;
                        for (const PourLoad* load : from)
                            for (const Item* d : load->drills)
                                if (d->first <= layer && layer <= d->last) {
                                    const std::vector<std::size_t> under = islands[slot]->under(*d);
                                    if (std::find(under.begin(), under.end(), u) != under.end()) src.push_back(d);
                                }
                        for (const PourLoad* load : to)
                            for (const Item* d : load->drills)
                                if (d->first <= layer && layer <= d->last) {
                                    const std::vector<std::size_t> under = islands[slot]->under(*d);
                                    if (std::find(under.begin(), under.end(), u) != under.end()) snk.push_back(d);
                                }
                        const bool direct_from = !src.empty(), direct_to = !snk.empty();
                        if (direct_from) any_from = true;
                        if (direct_to) any_to = true;
                        if (!direct_from)
                            for (std::size_t vi = 0; vi < inter_vias.size(); ++vi)
                                if (via_is_src[vi] && inter_vias[vi].hit_pairs.count({slot, u}) != 0) src.push_back(inter_vias[vi].item);
                        if (!direct_to)
                            for (std::size_t vi = 0; vi < inter_vias.size(); ++vi)
                                if (!via_is_src[vi] && inter_vias[vi].hit_pairs.count({slot, u}) != 0) snk.push_back(inter_vias[vi].item);
                        if (src.empty() || snk.empty() || need <= 0) continue;
                        std::vector<Point> neck_u;
                        const Nm w_u = islands[slot]->width_between(u, src, snk, need, &neck_u);
                        width_sum += w_u;
                        if (w_u > 0) {
                            if (!direct_from) direct_from_only = false;
                            if (!direct_to) direct_to_only = false;
                        }
                        if (!neck_u.empty() && slot_neck[slot].empty()) slot_neck[slot] = std::move(neck_u);
                    }
                    has_direct_from[slot] = any_from && direct_from_only;
                    has_direct_to[slot] = any_to && direct_to_only;
                    r_cu[slot] = need > 0 ? static_cast<double>(width_sum) / static_cast<double>(need) : 0.0;
                }
                std::size_t best_slot = slot_islands.begin()->first;
                const auto direct_sides = [&](std::size_t s) -> int {
                    return (has_direct_from[s] ? 1 : 0) + (has_direct_to[s] ? 1 : 0);
                };
                for (const auto& [slot, u_list] : slot_islands) {
                    if (r_cu[slot] > r_cu[best_slot] + eps ||
                        (std::abs(r_cu[slot] - r_cu[best_slot]) <= eps &&
                         (direct_sides(slot) > direct_sides(best_slot) ||
                          (direct_sides(slot) == direct_sides(best_slot) && layers[slot] < layers[best_slot]))))
                        best_slot = slot;
                }
                if (r_cu[best_slot] >= 1.0 - eps && has_direct_from[best_slot] && has_direct_to[best_slot]) return;
                std::map<std::size_t, double> c_src, c_snk;
                for (std::size_t vi = 0; vi < inter_vias.size(); ++vi) {
                    const InterVia& v = inter_vias[vi];
                    const double share = v.credit / static_cast<double>(v.comp_slots.size() - 1);
                    for (const std::size_t slot : v.comp_slots) {
                        if (slot == best_slot && has_direct_from[best_slot] && has_direct_to[best_slot]) continue;
                        (via_is_src[vi] ? c_src[slot] : c_snk[slot]) += share;
                    }
                }
                double r_eff_sum = 0.0, r_cu_sum = 0.0;
                for (const auto& [slot, u_list] : slot_islands) {
                    r_cu_sum += r_cu[slot];
                    double r_eff = r_cu[slot];
                    if (slot != best_slot) {
                        const double r_via = amps > 0 ? std::min(c_src[slot], c_snk[slot]) / amps : 0.0;
                        r_eff = std::min(r_cu[slot], r_via);
                    } else if (!has_direct_from[best_slot] || !has_direct_to[best_slot]) {
                        double cap_amps = 0.0;
                        if (!has_direct_from[best_slot] && !has_direct_to[best_slot]) cap_amps = std::min(c_src[best_slot], c_snk[best_slot]);
                        else if (!has_direct_from[best_slot]) cap_amps = c_src[best_slot];
                        else cap_amps = c_snk[best_slot];
                        const double r_via = amps > 0 ? cap_amps / amps : 0.0;
                        r_eff = std::min(r_cu[best_slot], r_via);
                    }
                    r_eff_sum += r_eff;
                }
                if (r_eff_sum + eps >= 1.0) return;
                const Nm needs_ref = needs_by_slot[best_slot];
                const Nm has_eff = static_cast<Nm>(std::floor(r_eff_sum * static_cast<double>(needs_ref)));
                PourFinding finding;
                finding.net = net;
                finding.measured = true;
                finding.amps = amps;
                finding.needs = needs_ref;
                finding.has = has_eff;
                double worst_r = std::numeric_limits<double>::infinity();
                for (const auto& [slot, u_list] : slot_islands) {
                    if (slot_neck[slot].empty()) continue;
                    if (r_cu[slot] < worst_r) {
                        worst_r = r_cu[slot];
                        finding.neck = slot_neck[slot];
                    }
                }
                std::string cause;
                if (r_cu_sum + eps >= 1.0) cause = " (stitching-via ampacity shortfall between parallel layers; copper capacity is sufficient)";
                else if (r_eff_sum + eps < r_cu_sum) cause = " (copper width shortfall and stitching-via ampacity shortfall across parallel layers)";
                else cause = " (copper width shortfall across parallel layers)";
                finding.text = place + ": " + std::to_string(amps) + " A " + who + " crosses combined parallel capacity " +
                               std::to_string(layout::to_mm(finding.has)) + " mm equivalent where " + std::to_string(layout::to_mm(needs_ref)) + " mm is needed" + cause;
                findings.push_back(std::move(finding));
            };
            judge(feeds, draws, std::min(fed, drawn), "between the pins that feed it and those that draw from it");
            for (const PourLoad* feed : feeds) judge({feed}, draws, std::min(std::abs(feed->amps), drawn), "from " + pins_of({feed}));
            for (const PourLoad* draw : draws) judge(feeds, {draw}, std::min(std::abs(draw->amps), fed), "to " + pins_of({draw}));
        }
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
    const std::size_t layer_count = board.rules.layers.size();
    std::vector<PlaneGrid> planes(layer_count);
    std::vector<std::uint8_t> has_plane_grid(layer_count, 0);
    std::vector<std::optional<std::size_t>> ref_of(layer_count);
    for (std::size_t layer = 0; layer < layer_count; ++layer) {
        ref_of[layer] = board.reference_of(layer);
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && !on.regions.empty()) {
            planes[layer] = PlaneGrid(on, board.outline);
            has_plane_grid[layer] = 1;
        }
    }
    std::vector<Entry> entries;
    entries.reserve(board.fixed.size() + copper.size());
    std::vector<std::vector<const Item*>> fixed_pads_by_net(board.nets.size());
    for (const Item& item : board.fixed) {
        entries.push_back({&item, item.shape.bound(), entries.size(), false});
        if (item.kind == ItemKind::pad && item.net != no_net)
            fixed_pads_by_net[static_cast<std::size_t>(item.net)].push_back(&item);
    }
    for (const Item& item : copper) {
        if (item.first > item.last || item.last >= layer_count || item.net == no_net || static_cast<std::size_t>(item.net) >= board.nets.size() ||
            item.kind == ItemKind::pad || item.kind == ItemKind::keepout || item.shape.count == 0)
            throw RouteError("route: routed copper must be tracks and vias on stated nets and layers");
        entries.push_back({&item, item.shape.bound(), entries.size(), true});
        if (item.kind != ItemKind::track || item.shape.count < 2 || !board.nets[static_cast<std::size_t>(item.net)].bound) continue;
        const Point from = item.shape.core[0], to = item.shape.core[1];
        int before = ground_under_fast(board, ref_of, planes, has_plane_grid, item.first, from);
        if (seg_uniform_in_plane(board, ref_of, planes, has_plane_grid, item.first, from, to, before)) continue;
        const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
        for (std::int64_t step = 1; step <= steps; ++step) {
            const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
            const int here = ground_under_fast(board, ref_of, planes, has_plane_grid, item.first, at);
            if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) {
                report.splits.push_back(net_name(board, item.net) + " on " + board.rules.layers[item.first].name + " near " + std::to_string(layout::to_mm(at.x)) + ", " + std::to_string(layout::to_mm(at.y)));
                break;
            }
            before = here;
        }
    }
    std::vector<const Item*> wires;
    std::vector<std::vector<std::size_t>> wires_by_net(board.nets.size());
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::track || item.kind == ItemKind::via) {
            if (item.net != no_net) wires_by_net[static_cast<std::size_t>(item.net)].push_back(wires.size());
            wires.push_back(&item);
        }
    for (const Item& item : copper) {
        wires_by_net[static_cast<std::size_t>(item.net)].push_back(wires.size());
        wires.push_back(&item);
    }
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
        const std::vector<std::size_t>& net_wires = wires_by_net[static_cast<std::size_t>(net)];
        const std::vector<const Item*>& net_pads = fixed_pads_by_net[static_cast<std::size_t>(net)];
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
                for (const std::size_t index : net_wires) {
                    const Item& other = *wires[index];
                    if (taken[index] || other.kind != ItemKind::track || !shares_layer(*from, other) || !touching(from->shape, other.shape)) continue;
                    const bool is_sense_wire = other.sense || other.owner == tap.first || other.owner == planned_sense;
                    const bool in_pad = std::any_of(ends.begin(), ends.end(), [&](const Item* end) {
                        return shares_layer(other, *end) && touching(disc(other.shape.core[0], 0), end->shape) &&
                               (other.shape.count < 2 || touching(disc(other.shape.core[1], 0), end->shape));
                    });
                    if (is_sense_wire && in_pad) {
                        taken[index] = 1;
                        reached.push_back(&other);
                    }
                }
                continue;
            }
            for (const std::size_t index : net_wires) {
                const Item& other = *wires[index];
                if (taken[index] || !shares_layer(*from, other) || !touching(from->shape, other.shape)) continue;
                taken[index] = 1;
                reached.push_back(&other);
                for (const Item* pad : net_pads)
                    if (pad->owner != tap.first && pad->owner != tap.second && shares_layer(other, *pad) && touching(other.shape, pad->shape))
                        joint = pad->owner;
                if (other.kind != ItemKind::via) continue;
                for (std::size_t layer = other.first; layer <= other.last; ++layer) {
                    const PlaneGrid* pg = has_plane_grid[layer] ? &planes[layer] : nullptr;
                    if (board.rules.layers[layer].meets(net, other.shape.core[0], other.shape.radius, pg)) leak = where(other);
                }
            }
        }
        if (arrived)
            for (const std::size_t index : net_wires)
                if (taken[index]) sensing[index] = 1;
        if (!arrived) report.taps.push_back(tap.first + " does not reach " + tap.second + " by tracks of its own");
        else if (!leak.empty()) report.taps.push_back(tap.first + " meets its plane at a " + leak + " before it reaches " + tap.second);
        else if (!joint.empty()) report.taps.push_back(tap.first + " touches " + joint + " of its own net before it reaches " + tap.second);
    }
    const std::map<std::string, std::size_t> pads_named = pads_by_name(board);
    const auto amps_of = [&](const Item& pad) { return stated_amps(board, pads_named, pad); };
    const auto planted_in = [&](const Item& pad) {
        const Box pb = pad.shape.bound();
        const Point centre{(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2};
        for (std::size_t layer = pad.first; layer <= pad.last; ++layer) {
            const PlaneGrid* pg = has_plane_grid[layer] ? &planes[layer] : nullptr;
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(centre, pg) == pad.net) return true;
        }
        return false;
    };
    std::vector<const Item*> joined;
    joined.reserve(board.fixed.size() + wires.size());
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) joined.push_back(&item);
    for (std::size_t index = 0; index < wires.size(); ++index)
        if (!sensing[index]) joined.push_back(wires[index]);
    std::vector<std::vector<std::size_t>> contacts;
    std::vector<std::size_t> group;
    touches_and_group(joined, &contacts, &group);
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
        std::vector<const Item*> cluster;
        cluster.reserve(members.size());
        for (const std::size_t member : members) cluster.push_back(joined[member]);
        assign_via_gangs(board, cluster, touching, nodes);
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
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            const PlaneGrid* pg = has_plane_grid[layer] ? &planes[layer] : nullptr;
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(item.shape.core[0], pg) == item.net) {
                ++load.holes;
                load.drill = load.drill == 0 ? item.drill : std::min(load.drill, item.drill);
                break;
            }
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
        for (const Item* pad : fixed_pads_by_net[static_cast<std::size_t>(item.net)])
            if (in_own_pad(item, *pad)) {
                report.padded.push_back(where(item) + " on " + net_name(board, item.net) + " in " + pad->owner);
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
    std::vector<std::size_t> plane_base(layer_count, entries.size());
    std::size_t plane_nodes = 0;
    for (std::size_t layer = 0; layer < layer_count; ++layer) {
        islands.emplace_back(board, layer, drilled);
        plane_base[layer] = entries.size() + plane_nodes;
        plane_nodes += islands.back().count();
    }
    const std::vector<PourLoad> poured = pour_loads_from_group(board, joined, group);
    std::vector<std::size_t> plane_layers;
    std::vector<const Islands*> plane_islands;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.copper <= 0 || on.regions.empty()) continue;
        plane_layers.push_back(layer);
        plane_islands.push_back(&islands[layer]);
    }
    for (const PourFinding& finding : judge_pours_stack(board, plane_layers, plane_islands, poured, drilled)) report.pours.push_back(finding.text);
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
            if (one.drill > 0 && other.drill > 0 && !(one.net == other.net && drill_center(one) == drill_center(other)) &&
                !apart(disc(drill_center(one), one.drill / 2), disc(drill_center(other), other.drill / 2), board.rules.hole_spacing))
                report.holes.push_back(where(one) + " and " + where(other) + " have holes nearer than the hole spacing");
            if (!shares_layer(one, other)) continue;
            if (one.kind == ItemKind::keepout || other.kind == ItemKind::keepout) {
                if (one.kind != other.kind && touching(one.shape, other.shape)) {
                    const Item& ko = one.kind == ItemKind::keepout ? one : other;
                    const Item& cu = one.kind == ItemKind::keepout ? other : one;
                    const bool inductor_sense_block = (cu.sense || cu.owner == planned_sense) &&
                                                      (ko.owner.rfind("inductor_core_keepout_", 0) == 0 || ko.owner.rfind("inductor_opp_keepout_", 0) == 0);
                    const bool inductor_opp_ref_via = cu.kind == ItemKind::via && cu.net != no_net && board.references.count(cu.net) != 0 &&
                                                      ko.owner.rfind("inductor_opp_keepout_", 0) == 0;
                    if (!((board.iso_allows(ko.owner, cu.net) && !inductor_sense_block) || inductor_opp_ref_via))
                        report.keepouts.push_back(where(cu) + " lies in the keep-out " + ko.owner);
                }
                continue;
            }
            if (one.net != no_net && one.net == other.net) {
                if (!boxes_disjoint_check(a.bound, b.bound) && touching(one.shape, other.shape))
                    parent[root(parent, a.index)] = root(parent, b.index);
                continue;
            }
            const auto make_pair = [&]() {
                return where(one) + " on " + net_name(board, one.net) + " and " + where(other) + " on " + net_name(board, other.net);
            };
            const Nm gap = board.rules.between(one, other, board.nets);
            if (!boxes_disjoint_check(a.bound, b.bound) && touching(one.shape, other.shape))
                report.shorts.push_back(make_pair() + " touch");
            else if (!boxes_apart_check(a.bound, b.bound, gap) && !apart(one.shape, other.shape, gap))
                report.clearances.push_back(make_pair() + " are nearer than their clearance");
            else if ((one.drill > 0 && !apart(disc(drill_center(one), one.drill / 2), other.shape, board.rules.hole_clearance)) ||
                     (other.drill > 0 && !apart(disc(drill_center(other), other.drill / 2), one.shape, board.rules.hole_clearance)))
                report.holes.push_back(make_pair() + " have a hole nearer copper than the hole clearance");
        }
    }
    std::map<int, std::vector<std::size_t>> pads;
    for (const Entry& entry : entries)
        if (entry.item->kind == ItemKind::pad && entry.item->net != no_net) pads[entry.item->net].push_back(entry.index);
    std::map<int, std::vector<std::size_t>> pad_roots;
    for (const auto& [net, members] : pads) {
        std::vector<std::size_t> groups;
        groups.reserve(members.size());
        for (const std::size_t member : members) groups.push_back(root(parent, member));
        std::sort(groups.begin(), groups.end());
        groups.erase(std::unique(groups.begin(), groups.end()), groups.end());
        if (groups.size() == 1) ++report.joined;
        else report.opens.push_back(net_name(board, net) + " is in " + std::to_string(groups.size()) + " pieces across " + std::to_string(members.size()) + " pads");
        pad_roots.emplace(net, std::move(groups));
    }
    for (const Entry& entry : entries) {
        if (!entry.judged()) continue;
        const auto found = pad_roots.find(entry.item->net);
        const bool tied = found != pad_roots.end() &&
                          std::binary_search(found->second.begin(), found->second.end(), root(parent, entry.index));
        if (!tied) report.strays.push_back(where(*entry.item) + " on " + net_name(board, entry.item->net) + " reaches no pad of its net");
    }
    if (!board.bus_matches.empty()) {
        std::map<int, double> net_length;
        for (const Entry& entry : entries) {
            const Item& item = *entry.item;
            if (item.kind == ItemKind::track && item.net != no_net && item.shape.count >= 2)
                net_length[item.net] += length_of(item.shape.core[0], item.shape.core[1]);
        }
        for (const BusMatchGroup& group : board.bus_matches) {
            if (group.members.size() < 2 || group.tolerance <= 0) continue;
            double lo = std::numeric_limits<double>::max(), hi = 0;
            std::size_t valid = 0;
            for (const std::vector<int>& member : group.members) {
                if (member.empty()) continue;
                double sum = 0;
                for (const int net : member) {
                    const auto found = net_length.find(net);
                    if (found != net_length.end()) sum += found->second;
                }
                const double avg = sum / static_cast<double>(member.size());
                lo = std::min(lo, avg);
                hi = std::max(hi, avg);
                ++valid;
            }
            if (valid >= 2 && hi - lo > static_cast<double>(group.tolerance)) {
                std::ostringstream line;
                line << std::fixed << std::setprecision(2) << group.name << ": skew " << ((hi - lo) / layout::constants::nano_scale.value) << " mm exceeds "
                     << (static_cast<double>(group.tolerance) / layout::constants::nano_scale.value) << " mm";
                report.bus_skews.push_back(line.str());
            }
        }
    }
    if (!board.pairs.empty()) {
        std::map<int, std::vector<const Item*>> vias_by_net;
        for (const Entry& entry : entries) {
            const Item& item = *entry.item;
            if (item.kind == ItemKind::via && item.net != no_net)
                vias_by_net[item.net].push_back(&item);
        }
        const double max_reach = constants::pair_via_symmetry_reach.value;
        const auto check_side = [&](const std::vector<const Item*>& side, const std::vector<const Item*>& partner,
                                    int side_net, int partner_net) {
            for (const Item* via_item : side) {
                const Point pt = via_item->shape.core[0];
                double best_dist = std::numeric_limits<double>::infinity();
                for (const Item* other : partner)
                    best_dist = std::min(best_dist, length_of(pt, other->shape.core[0]));
                if (best_dist > max_reach) {
                    std::ostringstream line;
                    line << std::fixed << std::setprecision(2)
                         << net_name(board, side_net) << " via at (" << layout::to_mm(pt.x) << ", "
                         << layout::to_mm(pt.y) << ") mm has no " << net_name(board, partner_net)
                         << " partner via within " << (max_reach / layout::constants::nano_scale.value)
                         << " mm (nearest " << (best_dist / layout::constants::nano_scale.value) << " mm)";
                    report.pair_asymmetry.push_back(line.str());
                }
            }
        };
        for (const auto& [net_a, net_b] : board.pairs) {
            const auto it_a = vias_by_net.find(net_a);
            const auto it_b = vias_by_net.find(net_b);
            const std::vector<const Item*> empty_vias;
            const std::vector<const Item*>& vias_a = it_a == vias_by_net.end() ? empty_vias : it_a->second;
            const std::vector<const Item*>& vias_b = it_b == vias_by_net.end() ? empty_vias : it_b->second;
            if (vias_a.size() != vias_b.size()) {
                report.pair_asymmetry.push_back(
                    net_name(board, net_a) + " (" + std::to_string(vias_a.size()) + " vias) and " +
                    net_name(board, net_b) + " (" + std::to_string(vias_b.size()) +
                    " vias) have mismatched transition via counts");
            } else if (!vias_a.empty()) {
                check_side(vias_a, vias_b, net_a, net_b);
                check_side(vias_b, vias_a, net_b, net_a);
            }
        }
    }
    return report;
}

std::string scorecard_json(const CheckReport& report) {
    struct RuleEntry {
        const char* name;
        const char* status;
        std::size_t count;
    };
    const auto hard = [](std::size_t n) { return n == 0 ? "PASS" : "FAIL"; };
    const auto warn = [](std::size_t n) { return n == 0 ? "PASS" : "WARN"; };
    const std::array<RuleEntry, 14> rules{{
        {"shorts", hard(report.shorts.size()), report.shorts.size()},
        {"clearances", hard(report.clearances.size()), report.clearances.size()},
        {"holes", hard(report.holes.size()), report.holes.size()},
        {"edges", hard(report.edges.size()), report.edges.size()},
        {"keepouts", hard(report.keepouts.size()), report.keepouts.size()},
        {"opens", hard(report.opens.size()), report.opens.size()},
        {"strays", hard(report.strays.size()), report.strays.size()},
        {"splits", hard(report.splits.size()), report.splits.size()},
        {"ampacity", hard(report.starved.size()), report.starved.size()},
        {"kelvin_senses", hard(report.taps.size()), report.taps.size()},
        {"pours", hard(report.pours.size()), report.pours.size()},
        {"via_in_pad", (report.capped || report.padded.empty()) ? "PASS" : "FAIL", report.padded.size()},
        {"bus_skews", warn(report.bus_skews.size()), report.bus_skews.size()},
        {"pair_via_symmetry", warn(report.pair_asymmetry.size()), report.pair_asymmetry.size()},
    }};
    std::ostringstream out;
    out << "{\n"
        << "  \"pass\": " << (report.ok() ? "true" : "false") << ",\n"
        << "  \"faults\": " << report.faults() << ",\n"
        << "  \"items\": " << report.items << ",\n"
        << "  \"nets\": " << report.nets << ",\n"
        << "  \"joined\": " << report.joined << ",\n"
        << "  \"capped\": " << (report.capped ? "true" : "false") << ",\n"
        << "  \"rules\": {\n";
    for (std::size_t idx = 0; idx < rules.size(); ++idx) {
        const RuleEntry& rule = rules[idx];
        out << "    \"" << rule.name << "\": {\"status\": \"" << rule.status << "\", \"count\": " << rule.count << "}"
            << (idx + 1 < rules.size() ? "," : "") << "\n";
    }
    out << "  }\n}\n";
    return out.str();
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
    if (!bus_skews.empty()) section("bus match groups exceeding their skew tolerance", bus_skews);
    if (!pair_asymmetry.empty()) section("pair via asymmetry", pair_asymmetry);
    return out;
}

}
