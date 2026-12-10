#include "schgen/route_guard.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <tuple>

namespace schgen::route {
namespace {

constexpr std::int32_t none = -1;
constexpr std::array<Nm, 4> step_x{1, 0, -1, 0}, step_y{0, 1, 0, -1};

bool drilled_item(const Item& item) { return item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last); }

std::size_t cells_for(Nm width, Nm step) { return static_cast<std::size_t>((width + step - 1) / step); }

Nm floor_of(Nm value, Nm by) { return value >= 0 ? value / by : -((-value + by - 1) / by); }

std::vector<std::size_t> marked(const IslandPicture& picture, const Shape& shape, Nm within) {
    std::vector<std::size_t> out;
    const Box bound = layout::grown(shape.bound(), within + picture.step);
    const Nm first_column = std::max<Nm>(0, (bound.x0 - picture.origin.x) / picture.step), last_column = std::min(picture.columns - 1, (bound.x1 - picture.origin.x) / picture.step);
    const Nm first_row = std::max<Nm>(0, (bound.y0 - picture.origin.y) / picture.step), last_row = std::min(picture.rows - 1, (bound.y1 - picture.origin.y) / picture.step);
    for (Nm row = first_row; row <= last_row; ++row)
        for (Nm column = first_column; column <= last_column; ++column) {
            const std::size_t at = static_cast<std::size_t>(row * picture.columns + column);
            if (picture.copper[at] && !apart(disc(picture.centre(at), 0), shape, within)) out.push_back(at);
        }
    return out;
}

double distance_to(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1})), down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return std::sqrt(across * across + down * down);
}

double min_distance_to_boxes(Point at, const std::vector<Box>& boxes) {
    double best = std::numeric_limits<double>::infinity();
    for (const Box& box : boxes) best = std::min(best, distance_to(at, box));
    return best;
}

}

PourGuard::PourGuard(const World& world, const std::vector<std::size_t>& layers, bool spare, const std::map<std::size_t, const Islands*>& prebuilt, const std::map<int, double>& shares)
    : world_(world), spare_(spare), seen_(world.board().fixed.size()) {
    const Board& board = world.board();
    std::vector<const Item*> drilled;
    bool drilled_ready = false;
    const auto all_drilled = [&]() -> const std::vector<const Item*>& {
        if (!drilled_ready) {
            for (const Item& item : board.fixed)
                if (drilled_item(item)) drilled.push_back(&item);
            drilled_ready = true;
        }
        return drilled;
    };
    const std::vector<PourLoad> loads = loads_of(no_net, false);
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    Nm widest = 0;
    for (const ViaKind& kind : board.rules.vias) widest = std::max(widest, kind.pad);
    std::vector<std::size_t> active_layers;
    std::map<std::size_t, std::vector<const PourLoad*>> carried_by_layer;
    std::map<int, std::size_t> net_layer_count;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.copper <= 0 || on.regions.empty() || std::find(layers.begin(), layers.end(), layer) == layers.end()) continue;
        std::vector<const PourLoad*> carried;
        std::set<int> layer_nets;
        for (const PourLoad& load : loads)
            if (load.amps != 0 && !load.pads.empty() && board.references.count(load.net) == 0 && on.carries(load.net)) {
                carried.push_back(&load);
                layer_nets.insert(load.net);
            }
        if (carried.empty()) continue;
        const auto existing = prebuilt.find(layer);
        const Islands* source_islands = existing != prebuilt.end() ? existing->second : nullptr;
        if (!source_islands) source_islands = &islands_.emplace(layer, Islands(board, layer, all_drilled())).first->second;
        island_refs_[layer] = source_islands;
        active_layers.push_back(layer);
        carried_by_layer.emplace(layer, std::move(carried));
        for (const int net : layer_nets) ++net_layer_count[net];
    }
    std::set<int> multi_nets;
    std::map<int, std::vector<Box>> feed_boxes, draw_boxes;
    std::map<int, std::vector<const Item*>> stitch_vias;
    std::set<std::pair<std::size_t, std::size_t>> stack_bridged_islands;
    if (shares.empty()) {
        for (const auto& [net, count] : net_layer_count)
            if (count >= 2) multi_nets.insert(net);
        if (!multi_nets.empty()) {
            for (const PourLoad& load : loads) {
                if (load.amps == 0 || load.pads.empty() || multi_nets.count(load.net) == 0) continue;
                std::vector<Box>& dst = load.amps > 0 ? feed_boxes[load.net] : draw_boxes[load.net];
                for (const Item* pad : load.pads) dst.push_back(pad->shape.bound());
            }
            for (const Item* item : all_drilled()) {
                if (item->kind != ItemKind::via || multi_nets.count(item->net) == 0) continue;
                std::size_t hit_layers = 0;
                for (const std::size_t layer : active_layers) {
                    if (item->first > layer || layer > item->last) continue;
                    const Islands& on_isl = *island_refs_.at(layer);
                    const std::vector<std::size_t> under = on_isl.under(*item);
                    if (std::any_of(under.begin(), under.end(), [&](std::size_t u) { return on_isl.net(u) == item->net; })) ++hit_layers;
                }
                if (hit_layers >= 2) stitch_vias[item->net].push_back(item);
            }
            for (const int net : multi_nets) {
                std::vector<std::pair<std::size_t, std::size_t>> nodes;
                std::map<std::pair<std::size_t, std::size_t>, std::size_t> node_of;
                for (const std::size_t layer : active_layers) {
                    const Islands& on_isl = *island_refs_.at(layer);
                    for (std::size_t u = 0; u < on_isl.count(); ++u) {
                        if (on_isl.net(u) != net) continue;
                        node_of[{layer, u}] = nodes.size();
                        nodes.push_back({layer, u});
                    }
                }
                if (nodes.empty()) continue;
                std::vector<std::size_t> uf(nodes.size());
                std::iota(uf.begin(), uf.end(), std::size_t{0});
                const auto uf_root = [&](std::size_t x) {
                    while (uf[x] != x) {
                        uf[x] = uf[uf[x]];
                        x = uf[x];
                    }
                    return x;
                };
                for (const Item* item : all_drilled()) {
                    if (item->net != net) continue;
                    std::size_t first_node = nodes.size();
                    for (const std::size_t layer : active_layers) {
                        if (item->first > layer || layer > item->last) continue;
                        const Islands& on_isl = *island_refs_.at(layer);
                        for (const std::size_t u : on_isl.under(*item)) {
                            const auto it = node_of.find({layer, u});
                            if (it == node_of.end()) continue;
                            if (first_node == nodes.size()) first_node = it->second;
                            else uf[uf_root(first_node)] = uf_root(it->second);
                        }
                    }
                }
                std::vector<char> comp_feed(nodes.size(), 0), comp_draw(nodes.size(), 0);
                for (const PourLoad& load : loads) {
                    if (load.net != net || load.amps == 0) continue;
                    bool touched_any = false;
                    for (const Item* item : load.drills)
                        for (const std::size_t layer : active_layers) {
                            if (item->first > layer || layer > item->last) continue;
                            const Islands& on_isl = *island_refs_.at(layer);
                            for (const std::size_t u : on_isl.under(*item)) {
                                const auto it = node_of.find({layer, u});
                                if (it == node_of.end()) continue;
                                const std::size_t r = uf_root(it->second);
                                if (load.amps > 0) comp_feed[r] = 1;
                                else comp_draw[r] = 1;
                                touched_any = true;
                            }
                        }
                    if (!touched_any && !load.pads.empty()) {
                        const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via];
                        const Nm landing = kind.pad + coarse;
                        for (const Item* pad : load.pads) {
                            Item probe = *pad;
                            probe.net = net;
                            probe.shape = rectangle(layout::grown(pad->shape.bound(), landing));
                            for (const std::size_t layer : active_layers) {
                                const Islands& on_isl = *island_refs_.at(layer);
                                for (const std::size_t u : on_isl.under(probe)) {
                                    const auto it = node_of.find({layer, u});
                                    if (it == node_of.end()) continue;
                                    const std::size_t r = uf_root(it->second);
                                    if (load.amps > 0) comp_feed[r] = 1;
                                    else comp_draw[r] = 1;
                                }
                            }
                        }
                    }
                }
                for (std::size_t idx = 0; idx < nodes.size(); ++idx) {
                    const std::size_t r = uf_root(idx);
                    if (comp_feed[r] && comp_draw[r]) stack_bridged_islands.insert(nodes[idx]);
                }
            }
        }
    }
    for (const std::size_t layer : active_layers) {
        const Layer& on = board.rules.layers[layer];
        const std::vector<const PourLoad*>& carried = carried_by_layer.at(layer);
        const Islands& islands = *island_refs_.at(layer);
        const bool inner = layer > 0 && layer + 1 < board.rules.layers.size();
        const Nm reach = islands.reach(), least = islands.least();
        const std::size_t slack = cells_for(static_cast<Nm>(std::ceil(static_cast<double>(widest + 2 * reach) / constants::diagonal_share.value)), coarse) + 2;
        const auto picture_of = [&](std::size_t island) -> const IslandPicture& { return islands.picture(island); };
        struct Side {
            const PourLoad* load = nullptr;
            std::vector<std::size_t> cells;
            bool has_direct = false;
        };
        std::map<std::size_t, std::vector<Side>> feeding, drawing;
        for (const PourLoad* load : carried) {
            const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(load->net)].net_class].via];
            std::map<std::size_t, std::vector<std::size_t>> marks;
            std::set<std::size_t> direct_islands;
            for (const Item* item : load->drills)
                if (item->first <= layer && layer <= item->last)
                    for (const std::size_t island : islands.under(*item)) {
                        const std::vector<std::size_t> found = marked(picture_of(island), item->shape, coarse);
                        marks[island].insert(marks[island].end(), found.begin(), found.end());
                        direct_islands.insert(island);
                    }
            if (multi_nets.count(load->net) != 0) {
                const auto sv = stitch_vias.find(load->net);
                if (sv != stitch_vias.end()) {
                    std::vector<Box> my_boxes;
                    for (const Item* pad : load->pads) my_boxes.push_back(pad->shape.bound());
                    const std::vector<Box>& opp_boxes = load->amps > 0 ? draw_boxes[load->net] : feed_boxes[load->net];
                    for (const Item* v : sv->second) {
                        if (v->first > layer || layer > v->last) continue;
                        if (!opp_boxes.empty() && min_distance_to_boxes(v->shape.core[0], my_boxes) > min_distance_to_boxes(v->shape.core[0], opp_boxes)) continue;
                        for (const std::size_t island : islands.under(*v)) {
                            if (islands.net(island) != load->net || direct_islands.count(island) != 0) continue;
                            const std::vector<std::size_t> found = marked(picture_of(island), v->shape, coarse);
                            marks[island].insert(marks[island].end(), found.begin(), found.end());
                        }
                    }
                }
            }
            if (marks.empty()) {
                const Nm landing = kind.pad + coarse;
                for (const Item* pad : load->pads) {
                    Item probe = *pad;
                    probe.net = load->net;
                    probe.shape = rectangle(layout::grown(pad->shape.bound(), landing));
                    for (const std::size_t island : islands.under(probe)) {
                        const std::vector<std::size_t> found = marked(picture_of(island), pad->shape, landing);
                        marks[island].insert(marks[island].end(), found.begin(), found.end());
                    }
                }
            }
            if (marks.empty()) {
                Box pins = load->pads.front()->shape.bound();
                for (const Item* pad : load->pads) pins = layout::united(pins, pad->shape.bound());
                std::optional<std::pair<std::size_t, Point>> nearest;
                double best = std::numeric_limits<double>::infinity();
                for (std::size_t island = 0; island < islands.count(); ++island) {
                    if (islands.net(island) != load->net) continue;
                    const IslandPicture& picture = picture_of(island);
                    for (std::size_t at = 0; at < picture.copper.size(); ++at) {
                        if (!picture.copper[at]) continue;
                        const double away = distance_to(picture.centre(at), pins);
                        if (away >= best) continue;
                        best = away;
                        nearest = std::make_pair(island, picture.centre(at));
                    }
                }
                if (nearest) {
                    const Nm spread = static_cast<Nm>(vias_for(std::abs(load->amps), kind.drill)) * (kind.drill + board.rules.hole_spacing) + kind.pad / 2 + coarse;
                    marks[nearest->first] = marked(picture_of(nearest->first), disc(nearest->second, 0), spread);
                }
            }
            for (auto& [island, cells] : marks) {
                std::sort(cells.begin(), cells.end());
                cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
                if (!cells.empty()) (load->amps > 0 ? feeding : drawing)[island].push_back({load, std::move(cells), direct_islands.count(island) != 0});
            }
        }
        std::set<std::size_t> touched;
        for (const auto& entry : feeding) touched.insert(entry.first);
        for (const auto& entry : drawing) touched.insert(entry.first);
        for (const std::size_t island : touched) {
            const std::vector<Side>& feeds = feeding[island];
            const std::vector<Side>& draws = drawing[island];
            double fed = 0, drawn = 0;
            for (const Side& side : feeds) fed += std::abs(side.load->amps);
            for (const Side& side : draws) drawn += std::abs(side.load->amps);
            if (feeds.empty() || draws.empty()) {
                if (stack_bridged_islands.count({layer, island}) != 0) continue;
                const double alone = feeds.empty() ? drawn : fed;
                if (width_for(alone, on.copper, inner) <= least) continue;
                std::string pins;
                for (const Side& side : feeds.empty() ? draws : feeds)
                    for (const std::string& pin : side.load->pins) pins += (pins.empty() ? "" : ", ") + pin;
                lonely_.push_back("route: " + board.nets[static_cast<std::size_t>(islands.net(island))].name + " on " + on.name + ": " + pins + " put " + std::to_string(alone) +
                                  " A into a piece of its pour that no pin " + (feeds.empty() ? "feeds" : "draws from") + ", so the width that current needs cannot be kept while routing");
                continue;
            }
            Pour pour;
            pour.layer = layer;
            pour.island = island;
            pour.net = islands.net(island);
            std::vector<std::size_t> feed_pins, draw_pins;
            for (const std::vector<Side>* group : {&feeds, &draws})
                for (const Side& side : *group) {
                    Pin pin;
                    pin.amps = side.load->amps;
                    for (const Item* pad : side.load->pads) pin.pads.push_back(static_cast<std::size_t>(pad - &world_.item(0)));
                    pin.has_direct = side.has_direct;
                    pin.settled = std::any_of(side.load->drills.begin(), side.load->drills.end(), [&](const Item* item) { return item->first <= layer && layer <= item->last; });
                    pin.landed = pin.settled;
                    pin.band = side.cells;
                    pin.cells = side.cells;
                    (group == &feeds ? feed_pins : draw_pins).push_back(pour.pins.size());
                    pour.pins.push_back(std::move(pin));
                }
            pour.reach = reach;
            pour.picture = picture_of(island);
            const IslandPicture& picture = pour.picture;
            pour.bound = {picture.origin.x, picture.origin.y, picture.origin.x + picture.columns * picture.step, picture.origin.y + picture.rows * picture.step};
            pour.blocked.assign(picture.copper.size(), 0);
            pour.sides.assign(picture.copper.size(), 0);
            pour.pin_role.assign(picture.copper.size(), 0);
            for (const Pin& pin : pour.pins) {
                const std::uint8_t bit = pin.amps > 0 ? std::uint8_t{1} : (pin.amps < 0 ? std::uint8_t{2} : std::uint8_t{0});
                if (bit == 0) continue;
                for (const std::size_t at : pin.cells) pour.pin_role[at] |= bit;
            }
            for (Nm row = 0; row < picture.rows; ++row)
                for (Nm column = 0; column < picture.columns; ++column)
                    for (std::size_t side = 0; side < step_x.size(); ++side) {
                        const Nm next_column = column + step_x[side], next_row = row + step_y[side];
                        if (next_column >= 0 && next_row >= 0 && next_column < picture.columns && next_row < picture.rows)
                            pour.sides[static_cast<std::size_t>(row * picture.columns + column)] |= static_cast<std::uint8_t>(1u << side);
                    }
            const auto share_it = shares.find(pour.net);
            const auto judge = [&](const std::vector<std::size_t>& from, const std::vector<std::size_t>& to, double amps, CutKind kind, std::size_t pin_pad) {
                const Nm full = width_for(amps, on.copper, inner);
                const Nm needs = (share_it != shares.end() && share_it->second < 1.0)
                                     ? static_cast<Nm>(std::ceil(static_cast<double>(full) * std::max(0.0, share_it->second)))
                                     : full;
                if (needs <= least) return;
                Judge one;
                one.full_need = full;
                one.amps = amps;
                one.kind = kind;
                one.pin_pad = pin_pad;
                one.need = cells_for(needs, coarse);
                one.cap = one.need + slack;
                one.from = from;
                one.to = to;
                one.used.assign(picture.copper.size(), 0);
                one.feeder.assign(picture.copper.size(), none);
                one.outlet.assign(picture.copper.size(), none);
                share(pour, one);
                place(pour, one);
                one.emitted.assign(from.size(), 0);
                one.absorbed.assign(to.size(), 0);
                pour.judges.push_back(std::move(one));
            };
            judge(feed_pins, draw_pins, std::min(fed, drawn), CutKind::total, 0);
            for (const std::size_t feed : feed_pins)
                judge({feed}, draw_pins, std::min(std::abs(pour.pins[feed].amps), drawn), CutKind::feed, pour.pins[feed].pads.empty() ? std::size_t{0} : pour.pins[feed].pads.front());
            for (const std::size_t draw : draw_pins)
                judge(feed_pins, {draw}, std::min(std::abs(pour.pins[draw].amps), fed), CutKind::draw, pour.pins[draw].pads.empty() ? std::size_t{0} : pour.pins[draw].pads.front());
            if (pour.judges.empty()) continue;
            for (std::size_t one = 0; one < pour.judges.size(); ++one)
                for (std::size_t earlier = 0; earlier < one && !pour.judges[one].twin; ++earlier) {
                    const Judge& first = pour.judges[earlier];
                    Judge& second = pour.judges[one];
                    second.twin = !first.twin && first.need == second.need && first.cap == second.cap && first.source_room == second.source_room && first.sink_room == second.sink_room &&
                                  first.from == second.from && first.to == second.to;
                }
            for (Judge& one : pour.judges) {
                augment(pour, one, spare_ ? one.cap : one.need);
                label(one);
            }
            pours_.push_back(std::move(pour));
        }
    }
    if (shares.empty() && !multi_nets.empty()) {
        using GroupKey = std::tuple<int, CutKind, std::size_t>;
        std::map<GroupKey, std::vector<std::pair<std::size_t, std::size_t>>> grouped;
        for (std::size_t pi = 0; pi < pours_.size(); ++pi) {
            if (multi_nets.count(pours_[pi].net) == 0) continue;
            for (std::size_t ji = 0; ji < pours_[pi].judges.size(); ++ji) {
                const Judge& judge = pours_[pi].judges[ji];
                grouped[{pours_[pi].net, judge.kind, judge.pin_pad}].emplace_back(pi, ji);
            }
        }
        for (const auto& [key, members] : grouped) {
            std::set<std::size_t> distinct_layers;
            for (const auto& [pi, ji] : members) distinct_layers.insert(pours_[pi].layer);
            if (distinct_layers.size() < 2) continue;
            const std::size_t group_idx = groups_.size();
            ParallelGroup group;
            group.net = std::get<0>(key);
            group.kind = std::get<1>(key);
            group.pin_pad = std::get<2>(key);
            for (const auto& [pi, ji] : members) {
                Pour& pour = pours_[pi];
                Judge& judge = pour.judges[ji];
                pour.parallel = true;
                judge.group = group_idx;
                group.amps = std::max(group.amps, judge.amps);
                group.legs.push_back({pi, ji, judge.full_need, 0.0});
            }
            compute_via_caps(group, false);
            groups_.push_back(std::move(group));
        }
    }
}

void PourGuard::compute_via_caps(ParallelGroup& group, bool routed) {
    const std::size_t last = routed ? world_.size() : world_.board().fixed.size();
    const std::vector<PourLoad> loads = loads_of(group.net, routed);
    std::map<const Item*, double> via_load_amps;
    std::map<std::size_t, const PourLoad*> load_by_pad;
    for (const PourLoad& load : loads) {
        for (const Item* pad : load.pads) load_by_pad[static_cast<std::size_t>(pad - &world_.item(0))] = &load;
        if (load.amps == 0) continue;
        std::size_t via_count = 0;
        for (const Item* d : load.drills)
            if (d->kind == ItemKind::via) ++via_count;
        if (via_count == 0) continue;
        const double per_via = std::abs(load.amps) / static_cast<double>(via_count);
        for (const Item* d : load.drills)
            if (d->kind == ItemKind::via) via_load_amps[d] += per_via;
    }
    std::vector<Box> from_boxes, to_boxes;
    std::map<std::size_t, double> r_cu_layer;
    std::map<std::size_t, bool> direct_from_layer, direct_to_layer;
    bool any_direct_from = false, any_direct_to = false;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> legs_at;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = pour.judges[leg.judge];
        const Islands& islands = *island_refs_.at(pour.layer);
        legs_at[{pour.layer, pour.island}].push_back(li);
        const double r_leg = leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        r_cu_layer[pour.layer] += r_leg;
        const auto check_side = [&](const std::vector<std::size_t>& side, std::vector<Box>& boxes, bool& direct_flag, bool& any_flag) {
            for (const std::size_t p : side) {
                const Pin& pin = pour.pins[p];
                for (const std::size_t pad_id : pin.pads) boxes.push_back(world_.item(pad_id).shape.bound());
                if (pin.pads.empty()) continue;
                const auto found = load_by_pad.find(pin.pads.front());
                if (found == load_by_pad.end()) continue;
                for (const Item* d : found->second->drills) {
                    if (d->first > pour.layer || pour.layer > d->last) continue;
                    const std::vector<std::size_t> under = islands.under(*d);
                    if (std::find(under.begin(), under.end(), pour.island) != under.end()) {
                        direct_flag = true;
                        any_flag = true;
                        break;
                    }
                }
            }
        };
        check_side(judge.from, from_boxes, direct_from_layer[pour.layer], any_direct_from);
        check_side(judge.to, to_boxes, direct_to_layer[pour.layer], any_direct_to);
    }
    const double eps = constants::parallel_ratio_eps.value;
    std::size_t best_layer = r_cu_layer.begin()->first;
    const auto direct_sides = [&](std::size_t layer) -> int {
        return (direct_from_layer[layer] ? 1 : 0) + (direct_to_layer[layer] ? 1 : 0);
    };
    for (const auto& [layer, ratio] : r_cu_layer) {
        if (ratio > r_cu_layer[best_layer] + eps ||
            (std::abs(ratio - r_cu_layer[best_layer]) <= eps &&
             (direct_sides(layer) > direct_sides(best_layer) || (direct_sides(layer) == direct_sides(best_layer) && layer < best_layer))))
            best_layer = layer;
    }
    std::vector<double> c_src(group.legs.size(), 0.0), c_snk(group.legs.size(), 0.0);
    for (std::size_t id = 0; id < last; ++id) {
        if (!world_.present(id)) continue;
        const Item& v = world_.item(id);
        if (v.net != group.net || v.kind != ItemKind::via) continue;
        std::set<std::size_t> hit_layers;
        std::vector<std::size_t> hit_legs;
        for (const auto& [layer_ratio, ignored] : r_cu_layer) {
            if (v.first > layer_ratio || layer_ratio > v.last) continue;
            const Islands& islands = *island_refs_.at(layer_ratio);
            for (const std::size_t u : islands.under(v)) {
                const auto it = legs_at.find({layer_ratio, u});
                if (it == legs_at.end()) continue;
                hit_layers.insert(layer_ratio);
                hit_legs.insert(hit_legs.end(), it->second.begin(), it->second.end());
            }
        }
        if (hit_layers.size() < 2) continue;
        const double rating = v.drill > 0 ? via_amps(v.drill) : 0.0;
        const auto used = via_load_amps.find(&v);
        const double credit = used == via_load_amps.end() ? rating : std::max(0.0, rating - used->second);
        const double share = credit / static_cast<double>(hit_layers.size() - 1);
        const bool is_src = min_distance_to_boxes(v.shape.core[0], from_boxes) <= min_distance_to_boxes(v.shape.core[0], to_boxes);
        for (const std::size_t li : hit_legs) {
            const std::size_t leg_layer = pours_[group.legs[li].pour].layer;
            if (leg_layer == best_layer && direct_from_layer[best_layer] && direct_to_layer[best_layer]) continue;
            (is_src ? c_src[li] : c_snk[li]) += share;
        }
    }
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        ParallelLeg& leg = group.legs[li];
        const std::size_t leg_layer = pours_[leg.pour].layer;
        if (leg_layer != best_layer) {
            leg.via_cap = group.amps > 0 ? std::min(c_src[li], c_snk[li]) / group.amps : 0.0;
        } else {
            const bool need_src = any_direct_from && !direct_from_layer[best_layer];
            const bool need_snk = any_direct_to && !direct_to_layer[best_layer];
            if (need_src && need_snk) leg.via_cap = group.amps > 0 ? std::min(c_src[li], c_snk[li]) / group.amps : 0.0;
            else if (need_src) leg.via_cap = group.amps > 0 ? c_src[li] / group.amps : 0.0;
            else if (need_snk) leg.via_cap = group.amps > 0 ? c_snk[li] / group.amps : 0.0;
            else leg.via_cap = std::numeric_limits<double>::infinity();
        }
    }
}

std::vector<PourShortfall> PourGuard::shortfalls(Nm spare) const {
    std::vector<PourShortfall> out;
    for (const Pour& pour : pours_)
        for (const Judge& judge : pour.judges) {
            if (judge.group.has_value()) continue;
            const Nm step = pour.picture.step, needs = static_cast<Nm>(judge.need) * step, has = static_cast<Nm>(judge.flow) * step;
            if (has >= needs + spare) continue;
            PourShortfall gap{pour.net, pour.layer, needs + spare, has, {}};
            for (const std::size_t at : judge.neck) gap.neck.push_back(pour.picture.centre(at));
            out.push_back(std::move(gap));
        }
    const double eps = constants::parallel_ratio_eps.value;
    for (const ParallelGroup& group : groups_) {
        if (group.legs.empty()) continue;
        double combined = 0.0, best_r = -1.0, worst_r = std::numeric_limits<double>::infinity();
        std::size_t ref_idx = 0;
        std::optional<std::size_t> neck_idx;
        for (std::size_t li = 0; li < group.legs.size(); ++li) {
            const ParallelLeg& leg = group.legs[li];
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = pour.judges[leg.judge];
            const double r_cu = leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
            combined += std::min(leg.via_cap, r_cu);
            if (r_cu > best_r) {
                best_r = r_cu;
                ref_idx = li;
            }
            if (!judge.neck.empty() && r_cu < worst_r) {
                worst_r = r_cu;
                neck_idx = li;
            }
        }
        const ParallelLeg& ref_leg = group.legs[ref_idx];
        const Nm needs_ref = ref_leg.full_need;
        const double req_ratio = needs_ref > 0 ? static_cast<double>(needs_ref + spare) / static_cast<double>(needs_ref) : 1.0;
        if (combined + eps >= req_ratio) continue;
        const Nm has_eff = static_cast<Nm>(std::floor(combined * static_cast<double>(needs_ref)));
        PourShortfall gap{group.net, pours_[ref_leg.pour].layer, needs_ref + spare, has_eff, {}};
        if (neck_idx) {
            const ParallelLeg& weak = group.legs[*neck_idx];
            const Pour& weak_pour = pours_[weak.pour];
            for (const std::size_t at : weak_pour.judges[weak.judge].neck) gap.neck.push_back(weak_pour.picture.centre(at));
        }
        out.push_back(std::move(gap));
    }
    return out;
}

std::vector<PourLoad> PourGuard::loads_of(int net, bool routed) const {
    std::vector<const Item*> joined;
    const std::size_t last = routed ? world_.size() : world_.board().fixed.size();
    for (std::size_t id = 0; id < last; ++id) {
        const Item& item = world_.item(id);
        if (!world_.present(id) || item.kind == ItemKind::keepout || item.net == no_net || (net != no_net && item.net != net) || (item.kind != ItemKind::pad && item.sense)) continue;
        joined.push_back(&item);
    }
    return pour_loads(world_.board(), joined);
}

void PourGuard::place(const Pour& pour, Judge& judge) const {
    judge.source_of.assign(pour.picture.copper.size(), none);
    judge.sink_of.assign(pour.picture.copper.size(), none);
    for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
        for (const std::size_t at : pour.pins[judge.from[slot]].cells) judge.source_of[at] = static_cast<std::int32_t>(slot);
    for (std::size_t slot = 0; slot < judge.to.size(); ++slot)
        for (const std::size_t at : pour.pins[judge.to[slot]].cells)
            if (judge.source_of[at] == none) judge.sink_of[at] = static_cast<std::int32_t>(slot);
}

void PourGuard::share(const Pour& pour, Judge& judge) const {
    const auto rooms = [&](const std::vector<std::size_t>& side, std::vector<std::size_t>& room) {
        room.clear();
        double whole = 0;
        for (const std::size_t pin : side) whole += std::abs(pour.pins[pin].amps);
        for (const std::size_t pin : side)
            room.push_back(pour.pins[pin].landed ? judge.cap
                                                 : std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(static_cast<double>(judge.cap) * std::abs(pour.pins[pin].amps) / whole))));
    };
    rooms(judge.from, judge.source_room);
    rooms(judge.to, judge.sink_room);
}

bool PourGuard::reland(Pour& pour, std::vector<char>& moved, std::vector<char>& pin_changed) const {
    pin_changed.assign(pour.pins.size(), 0);
    const Board& board = world_.board();
    const std::vector<PourLoad> loads = loads_of(pour.net, true);
    std::map<std::size_t, const PourLoad*> holding;
    for (const PourLoad& load : loads)
        for (const Item* pad : load.pads) holding[static_cast<std::size_t>(pad - &world_.item(0))] = &load;
    const Islands& islands = *island_refs_.at(pour.layer);
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(pour.net)].net_class].via];
    bool changed = false;
    for (std::size_t pin_idx = 0; pin_idx < pour.pins.size(); ++pin_idx) {
        Pin& pin = pour.pins[pin_idx];
        if (pin.settled) continue;
        std::vector<std::size_t> landed;
        std::size_t count = 0;
        const auto found = holding.find(pin.pads.front());
        if (found != holding.end())
            for (const Item* item : found->second->drills) {
                if (item->first > pour.layer || pour.layer > item->last) continue;
                const std::vector<std::size_t> under = islands.under(*item);
                if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
                ++count;
                const std::vector<std::size_t> cells = marked(pour.picture, item->shape, coarse);
                landed.insert(landed.end(), cells.begin(), cells.end());
            }
        const bool whole = count >= vias_for(std::abs(pin.amps), kind.drill);
        if (!whole) landed.insert(landed.end(), pin.band.begin(), pin.band.end());
        std::sort(landed.begin(), landed.end());
        landed.erase(std::unique(landed.begin(), landed.end()), landed.end());
        if (landed == pin.cells && whole == pin.landed) continue;
        pin.landed = whole;
        for (const std::size_t at : pin.cells) moved[at] = 1;
        for (const std::size_t at : landed) moved[at] = 1;
        pin.cells = std::move(landed);
        pin_changed[pin_idx] = 1;
        changed = true;
    }
    if (changed) {
        pour.pin_role.assign(pour.picture.copper.size(), 0);
        for (const Pin& pin : pour.pins) {
            const std::uint8_t bit = pin.amps > 0 ? std::uint8_t{1} : (pin.amps < 0 ? std::uint8_t{2} : std::uint8_t{0});
            if (bit == 0) continue;
            for (const std::size_t at : pin.cells) pour.pin_role[at] |= bit;
        }
    }
    return changed;
}

void PourGuard::discover() {
    for (; seen_ < world_.size(); ++seen_) {
        const Item& item = world_.item(seen_);
        for (Pour& pour : pours_)
            if (item.net == pour.net && item.kind != ItemKind::keepout && layout::overlaps(layout::grown(item.shape.bound(), pour.reach), pour.bound)) pour.joins.push_back({seen_, false});
        if (!drilled_item(item)) continue;
        for (Pour& pour : pours_) {
            if (item.first > pour.layer || item.last < pour.layer || item.net == pour.net || !layout::overlaps(layout::grown(item.shape.bound(), pour.reach), pour.bound)) continue;
            std::vector<std::size_t> cells = pierced(pour.picture, item, pour.reach);
            if (!cells.empty()) pour.holes.push_back({seen_, std::move(cells), false});
        }
    }
}

bool PourGuard::touches(const Pour& pour, const Item& drilled) const {
    return drilled.first <= pour.layer && pour.layer <= drilled.last && drilled.net != pour.net && layout::overlaps(layout::grown(drilled.shape.bound(), pour.reach), pour.bound);
}

bool PourGuard::settle(Pour& pour) {
    if (pour.settled == world_.changes()) return true;
    for (const Hole& hole : pour.holes)
        if (world_.present(hole.id) != hole.applied) return false;
    for (const Join& join : pour.joins)
        if (world_.present(join.id) != join.applied) return false;
    pour.settled = world_.changes();
    return true;
}

void PourGuard::refresh(Pour& pour) {
    if (settle(pour)) return;
    pour.settled = world_.changes();
    bool cutting = false, freeing = false, joined = false;
    std::vector<char> moved(pour.picture.copper.size(), 0);
    std::vector<std::size_t> newly_cut, changed;
    for (Join& join : pour.joins) {
        const bool live = world_.present(join.id);
        if (live == join.applied) continue;
        join.applied = live;
        joined = true;
    }
    std::vector<char> pin_changed;
    const bool landed = joined && reland(pour, moved, pin_changed);
    for (Hole& hole : pour.holes) {
        const bool live = world_.present(hole.id);
        if (live == hole.applied) continue;
        hole.applied = live;
        for (const std::size_t at : hole.cells) {
            if (live) {
                if (++pour.blocked[at] == 1) {
                    newly_cut.push_back(at);
                    if (!moved[at]) {
                        moved[at] = 1;
                        changed.push_back(at);
                    }
                    cutting = true;
                }
            } else {
                if (--pour.blocked[at] == 0) {
                    if (!moved[at]) {
                        moved[at] = 1;
                        changed.push_back(at);
                    }
                    freeing = true;
                }
            }
        }
    }
    if (cutting || freeing || landed) {
        std::vector<Flow> before;
        for (std::size_t idx = 0; idx < pour.judges.size(); ++idx) {
            Judge& judge = pour.judges[idx];
            judge.wrote.clear();
            bool pin_hit = false;
            if (landed) {
                for (const std::size_t p : judge.from)
                    if (pin_changed[p]) {
                        pin_hit = true;
                        break;
                    }
                for (std::size_t i = 0; !pin_hit && i < judge.to.size(); ++i)
                    if (pin_changed[judge.to[i]]) pin_hit = true;
            }
            if (pin_hit) {
                share(pour, judge);
                place(pour, judge);
            }
            bool hit_cut = false;
            if (!pin_hit && cutting) {
                for (const std::size_t at : newly_cut)
                    if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) {
                        hit_cut = true;
                        break;
                    }
            }
            const bool can_grow = judge.flow < judge.cap && (!judge.maxed || freeing || pin_hit);
            if (!pin_hit && !hit_cut && !can_grow) continue;
            before.push_back({idx, judge.flow, judge.path});
            const std::size_t old_flow = judge.flow;
            if (hit_cut || pin_hit) {
                cut(pour, judge);
                if (judge.flow < old_flow) judge.maxed = false;
            }
            if (freeing || pin_hit) judge.maxed = false;
            if (judge.flow < judge.cap && !judge.maxed) augment(pour, judge, judge.cap);
            label(judge);
        }
        forget(pour, before, moved, changed);
    }
    if (joined && pour.parallel) {
        std::set<std::size_t> affected_groups;
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) affected_groups.insert(*judge.group);
        for (const std::size_t group_idx : affected_groups) compute_via_caps(groups_[group_idx], true);
    }
    if (pour.parallel && (cutting || freeing || landed || joined)) {
        ++parallel_epoch_;
        parallel_verdicts_.clear();
        parallel_block_safe_.clear();
    }
}

void PourGuard::forget(Pour& pour, const std::vector<Flow>& before, std::vector<char>& moved, const std::vector<std::size_t>& changed) const {
    for (const Flow& old : before)
        if (old.flow != pour.judges[old.index].flow) {
            for (Tile& tile : pour.tiles) {
                tile.verdicts.clear();
                tile.cuts.clear();
            }
            return;
        }
    const IslandPicture& picture = pour.picture;
    if (before.empty()) {
        if (changed.empty() || pour.tiles.empty()) return;
        std::vector<std::pair<Nm, Nm>> pts;
        pts.reserve(changed.size());
        for (const std::size_t at : changed) pts.emplace_back(static_cast<Nm>(at) % picture.columns, static_cast<Nm>(at) / picture.columns);
        const auto touched_fast = [&](const Box& centres, Nm radius) {
            const Nm range = pour.reach + radius, step = picture.step;
            const Nm first_column = floor_of(centres.x0 - range - picture.origin.x, step) - 1, last_column = floor_of(centres.x1 + range - picture.origin.x, step) + 1;
            const Nm first_row = floor_of(centres.y0 - range - picture.origin.y, step) - 1, last_row = floor_of(centres.y1 + range - picture.origin.y, step) + 1;
            const Nm grow = static_cast<Nm>(constants::reroute_reach.value) * (std::max(last_column - first_column, last_row - first_row) + 1) + 1;
            const Nm low_column = std::max<Nm>(0, first_column - grow), high_column = std::min(picture.columns - 1, last_column + grow);
            const Nm low_row = std::max<Nm>(0, first_row - grow), high_row = std::min(picture.rows - 1, last_row + grow);
            if (low_column > high_column || low_row > high_row) return false;
            for (const auto& [col, row] : pts)
                if (col >= low_column && col <= high_column && row >= low_row && row <= high_row) return true;
            return false;
        };
        for (Tile& tile : pour.tiles) {
            if ((tile.verdicts.empty() && tile.cuts.empty()) || !touched_fast(tile.centres, tile.radius)) continue;
            for (auto entry = tile.verdicts.begin(); entry != tile.verdicts.end();) {
                const Site& key = entry->first;
                entry = touched_fast({key.x, key.y, key.x, key.y}, key.radius) ? tile.verdicts.erase(entry) : std::next(entry);
            }
            for (auto entry = tile.cuts.begin(); entry != tile.cuts.end();) entry = touched_fast(entry->second.centres, 0) ? tile.cuts.erase(entry) : std::next(entry);
        }
        return;
    }
    const std::size_t count = moved.size();
    std::vector<char> local(count), old_hit(count), new_hit(count);
    for (const Flow& old : before) {
        const Judge& now = pour.judges[old.index];
        if (now.wrote.empty()) continue;
        std::fill(local.begin(), local.end(), 0);
        std::fill(old_hit.begin(), old_hit.end(), 0);
        std::fill(new_hit.begin(), new_hit.end(), 0);
        for (const std::size_t at : now.wrote) {
            local[at] = 1;
            if (old.path[at] != none) old_hit[static_cast<std::size_t>(old.path[at])] = 1;
            if (now.path[at] != none) new_hit[static_cast<std::size_t>(now.path[at])] = 1;
        }
        for (std::size_t at = 0; at < count; ++at)
            if (local[at] || (old.path[at] != none && old_hit[static_cast<std::size_t>(old.path[at])]) || (now.path[at] != none && new_hit[static_cast<std::size_t>(now.path[at])]))
                moved[at] = 1;
    }
    const std::size_t columns = static_cast<std::size_t>(picture.columns), rows = static_cast<std::size_t>(picture.rows);
    std::vector<std::uint32_t> sum((columns + 1) * (rows + 1), 0);
    for (std::size_t row = 0; row < rows; ++row)
        for (std::size_t column = 0; column < columns; ++column)
            sum[(row + 1) * (columns + 1) + column + 1] = sum[row * (columns + 1) + column + 1] + sum[(row + 1) * (columns + 1) + column] - sum[row * (columns + 1) + column] +
                                                          static_cast<std::uint32_t>(moved[row * columns + column]);
    const auto touched = [&](const Box& centres, Nm radius) {
        const Nm range = pour.reach + radius, step = picture.step;
        const Nm first_column = floor_of(centres.x0 - range - picture.origin.x, step) - 1, last_column = floor_of(centres.x1 + range - picture.origin.x, step) + 1;
        const Nm first_row = floor_of(centres.y0 - range - picture.origin.y, step) - 1, last_row = floor_of(centres.y1 + range - picture.origin.y, step) + 1;
        const Nm grow = static_cast<Nm>(constants::reroute_reach.value) * (std::max(last_column - first_column, last_row - first_row) + 1) + 1;
        const Nm low_column = std::max<Nm>(0, first_column - grow), high_column = std::min(picture.columns - 1, last_column + grow);
        const Nm low_row = std::max<Nm>(0, first_row - grow), high_row = std::min(picture.rows - 1, last_row + grow);
        if (low_column > high_column || low_row > high_row) return false;
        const auto at = [&](Nm row, Nm column) { return sum[static_cast<std::size_t>(row) * (columns + 1) + static_cast<std::size_t>(column)]; };
        return at(high_row + 1, high_column + 1) - at(low_row, high_column + 1) - at(high_row + 1, low_column) + at(low_row, low_column) != 0;
    };
    for (Tile& tile : pour.tiles) {
        if ((tile.verdicts.empty() && tile.cuts.empty()) || !touched(tile.centres, tile.radius)) continue;
        for (auto entry = tile.verdicts.begin(); entry != tile.verdicts.end();) {
            const Site& key = entry->first;
            entry = touched({key.x, key.y, key.x, key.y}, key.radius) ? tile.verdicts.erase(entry) : std::next(entry);
        }
        for (auto entry = tile.cuts.begin(); entry != tile.cuts.end();) entry = touched(entry->second.centres, 0) ? tile.cuts.erase(entry) : std::next(entry);
    }
}

PourGuard::Tile& PourGuard::tile_of(Pour& pour, const Site& key) const {
    const Nm side = static_cast<Nm>(constants::verdict_tile.value) * pour.picture.step;
    if (pour.tiles.empty()) {
        pour.tile_columns = (pour.picture.columns * pour.picture.step + side - 1) / side;
        pour.tile_rows = (pour.picture.rows * pour.picture.step + side - 1) / side;
        pour.tiles.resize(static_cast<std::size_t>(pour.tile_columns * pour.tile_rows));
    }
    const Nm column = std::clamp<Nm>(floor_of(key.x - pour.picture.origin.x, side), 0, pour.tile_columns - 1);
    const Nm row = std::clamp<Nm>(floor_of(key.y - pour.picture.origin.y, side), 0, pour.tile_rows - 1);
    return pour.tiles[static_cast<std::size_t>(row * pour.tile_columns + column)];
}

bool PourGuard::admits(const Item& drilled) {
    if (!drilled_item(drilled)) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, drilled)) continue;
        if (pour.parallel) {
            touched_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) touched_groups.push_back(*judge.group);
            continue;
        }
        refresh(pour);
        const auto checked = [&](const Item& hole, bool kept) {
            if (verify_ && keeps(pour, hole) != kept)
                throw RouteError("route: the pour guard's cached verdict for a hole at " + std::to_string(layout::to_mm(hole.shape.core[0].x)) + "," +
                                 std::to_string(layout::to_mm(hole.shape.core[0].y)) + " differs from the verdict judged again");
            return kept;
        };
        const auto judged = [&](const Item& hole) {
            const Site key{hole.shape.core[0].x, hole.shape.core[0].y, hole.shape.radius};
            Tile& tile = tile_of(pour, key);
            const auto found = tile.verdicts.find(key);
            if (found != tile.verdicts.end()) return checked(hole, found->second);
            std::vector<std::size_t> cells = pierced(pour.picture, hole, pour.reach);
            cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
            std::sort(cells.begin(), cells.end());
            const auto shared = tile.cuts.find(cells);
            bool kept = false;
            if (shared != tile.cuts.end()) {
                kept = checked(hole, shared->second.kept);
            } else {
                kept = keeps(pour, cells);
                Box centres{key.x, key.y, key.x, key.y};
                for (const std::size_t at : cells) {
                    const Point centre = pour.picture.centre(at);
                    centres = layout::united(centres, Box{centre.x, centre.y, centre.x, centre.y});
                }
                tile.cuts.emplace(cells, Cut{centres, kept});
            }
            tile.centres = tile.verdicts.empty() ? Box{key.x, key.y, key.x, key.y} : layout::united(tile.centres, Box{key.x, key.y, key.x, key.y});
            tile.radius = tile.verdicts.empty() ? key.radius : std::max(tile.radius, key.radius);
            tile.verdicts.emplace(key, kept);
            return kept;
        };
        if (drilled.shape.count == 1) {
            const Site key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius};
            const Tile& tile = tile_of(pour, key);
            const auto found = tile.verdicts.find(key);
            if (found != tile.verdicts.end()) {
                if (!checked(drilled, found->second)) return false;
                continue;
            }
            const Nm side = static_cast<Nm>(constants::verdict_block.value) * pour.picture.step;
            Item block = drilled;
            block.shape.core[0] = {pour.picture.origin.x + floor_of(key.x - pour.picture.origin.x, side) * side + side / 2, pour.picture.origin.y + floor_of(key.y - pour.picture.origin.y, side) * side + side / 2};
            block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
            if (judged(block)) continue;
        }
        if (!judged(drilled)) return false;
    }
    if (touched_pours.empty()) return true;
    std::sort(touched_groups.begin(), touched_groups.end());
    touched_groups.erase(std::unique(touched_groups.begin(), touched_groups.end()), touched_groups.end());
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    if (drilled.shape.count == 1) {
        const ParallelSiteKey site_key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius,
                                       static_cast<std::int64_t>(drilled.first), static_cast<std::int64_t>(drilled.last), static_cast<std::int64_t>(drilled.net)};
        const auto check_parallel = [&](bool kept) {
            if (verify_ && keeps_parallel(drilled, touched_pours, touched_groups) != kept)
                throw RouteError("route: the pour guard's cached parallel verdict for a hole at " + std::to_string(layout::to_mm(drilled.shape.core[0].x)) + "," +
                                 std::to_string(layout::to_mm(drilled.shape.core[0].y)) + " differs from the verdict judged again");
            return kept;
        };
        const auto found = parallel_verdicts_.find(site_key);
        if (found != parallel_verdicts_.end()) return check_parallel(found->second);
        const Nm side = static_cast<Nm>(constants::verdict_block.value) * pours_[touched_pours.front()].picture.step;
        Item block = drilled;
        block.shape.core[0] = {floor_of(site_key.x, side) * side + side / 2, floor_of(site_key.y, side) * side + side / 2};
        block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
        const ParallelSiteKey block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius, site_key.first, site_key.last, site_key.net};
        const auto block_found = parallel_block_safe_.find(block_key);
        if (block_found != parallel_block_safe_.end()) {
            if (block_found->second) return check_parallel(true);
        } else {
            const bool safe = parallel_zero_reroute_safe(block);
            parallel_block_safe_.emplace(block_key, safe);
            if (safe) return check_parallel(true);
        }
        const bool kept = keeps_parallel(drilled, touched_pours, touched_groups);
        parallel_verdicts_.emplace(site_key, kept);
        return kept;
    }
    return keeps_parallel(drilled, touched_pours, touched_groups);
}

bool PourGuard::quiet(const Item& drilled) {
    if (!drilled_item(drilled)) return true;
    discover();
    for (Pour& pour : pours_) {
        if (!touches(pour, drilled)) continue;
        if (!settle(pour)) return false;
        if (!pour.parallel) continue;
        for (const Judge& judge : pour.judges) {
            if (!judge.group.has_value()) continue;
            for (const ParallelLeg& leg : groups_[*judge.group].legs)
                if (!settle(pours_[leg.pour])) return false;
        }
    }
    return true;
}

bool PourGuard::holds(int net) {
    discover();
    for (Pour& pour : pours_) {
        if (pour.net != net) continue;
        refresh(pour);
        for (const Judge& judge : pour.judges) {
            if (judge.group.has_value()) continue;
            if (judge.flow < judge.need) return false;
        }
    }
    const double eps = constants::parallel_ratio_eps.value;
    for (const ParallelGroup& group : groups_) {
        if (group.net != net) continue;
        double combined = 0.0;
        for (const ParallelLeg& leg : group.legs) {
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = pour.judges[leg.judge];
            const double r_cu = leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
            combined += std::min(leg.via_cap, r_cu);
        }
        if (combined + eps < 1.0) return false;
    }
    return true;
}

bool PourGuard::keeps(const Pour& pour, const Item& drilled) {
    std::vector<std::size_t> cells = pierced(pour.picture, drilled, pour.reach);
    cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
    std::sort(cells.begin(), cells.end());
    return keeps(pour, cells);
}

bool PourGuard::keeps(const Pour& pour, const std::vector<std::size_t>& cells) {
    if (cells.empty()) return true;
    std::vector<std::pair<std::int32_t, std::size_t>> crossed;
    std::vector<std::pair<std::size_t, const Judge*>> mending;
    for (const Judge& judge : pour.judges) {
        if (judge.twin) continue;
        crossed.clear();
        for (const std::size_t at : cells)
            cuts(pour, judge, at, crossed);
        std::sort(crossed.begin(), crossed.end());
        std::size_t crossing = static_cast<std::size_t>(std::unique(crossed.begin(), crossed.end(), [](const auto& one, const auto& other) { return one.first == other.first; }) - crossed.begin());
        for (const auto& [from, to] : judge.direct)
            if (std::binary_search(cells.begin(), cells.end(), from) || std::binary_search(cells.begin(), cells.end(), to)) ++crossing;
        if (crossing == 0 || judge.flow >= judge.need + crossing) continue;
        if (judge.flow < judge.need) return false;
        mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
    }
    std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
    for (const auto& [wanted, judge] : mending) {
        bool kept = false, whole = false;
        for (std::size_t widths = 1; widths <= static_cast<std::size_t>(constants::reroute_reach.value) && !kept && !whole; ++widths)
            kept = reroutes(pour, *judge, cells, wanted, widths, whole);
        if (!kept && !whole) kept = reroutes(pour, *judge, cells, wanted, static_cast<std::size_t>(constants::reroute_far.value), whole);
        if (!kept) return false;
    }
    return keeps_connectivity(pour, cells);
}

bool PourGuard::keeps_connectivity(const Pour& pour, const std::vector<std::size_t>& cells) {
    if (cells.empty()) return true;
    const IslandPicture& picture = pour.picture;
    const std::size_t total_cells = picture.copper.size();
    Scratch& work = scratch_;
    if (work.holed.size() < total_cells) {
        work.holed.assign(total_cells, 0);
        work.hole_stamp = 0;
    }
    const auto reserve_stamps = [&](std::uint32_t count) {
        if (work.hole_stamp > std::numeric_limits<std::uint32_t>::max() - count - 1) {
            std::fill(work.holed.begin(), work.holed.end(), 0);
            work.hole_stamp = 0;
        }
        const std::uint32_t first = work.hole_stamp + 1;
        work.hole_stamp += count;
        return first;
    };
    const std::uint32_t cut_tag = reserve_stamps(1);
    for (const std::size_t at : cells) work.holed[at] = cut_tag;
    for (const Pin& pin : pour.pins) {
        if (pin.amps == 0 || pin.cells.empty()) continue;
        bool had_open = false, stays_open = false;
        for (const std::size_t at : pin.cells) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            had_open = true;
            if (work.holed[at] != cut_tag) {
                stays_open = true;
                break;
            }
        }
        if (had_open && !stays_open) return false;
    }
    const std::uint32_t rim_tag = reserve_stamps(1);
    work.starts.clear();
    for (const std::size_t at : cells) {
        const Nm col = static_cast<Nm>(at) % picture.columns, row = static_cast<Nm>(at) / picture.columns;
        for (std::size_t side = 0; side < step_x.size(); ++side) {
            const Nm nc = col + step_x[side], nr = row + step_y[side];
            if (nc < 0 || nr < 0 || nc >= picture.columns || nr >= picture.rows) continue;
            const std::size_t next = static_cast<std::size_t>(nr * picture.columns + nc);
            if (picture.copper[next] && pour.blocked[next] == 0 && work.holed[next] != cut_tag && work.holed[next] != rim_tag) {
                work.holed[next] = rim_tag;
                work.starts.push_back(static_cast<std::uint32_t>(next));
            }
        }
    }
    if (work.starts.size() < 2) return true;
    const std::uint32_t max_clusters = static_cast<std::uint32_t>(work.starts.size());
    std::uint32_t cut_cur = cut_tag;
    std::uint32_t rim_cur = rim_tag;
    if (work.hole_stamp > std::numeric_limits<std::uint32_t>::max() / 2 || max_clusters > std::numeric_limits<std::uint32_t>::max() / 2) {
        std::fill(work.holed.begin(), work.holed.end(), 0);
        work.hole_stamp = 0;
        cut_cur = reserve_stamps(1);
        for (const std::size_t at : cells) work.holed[at] = cut_cur;
        rim_cur = reserve_stamps(1);
        for (const std::uint32_t at : work.starts) work.holed[at] = rim_cur;
    }
    const std::uint32_t base_tag = reserve_stamps(max_clusters);
    std::uint32_t clusters = 0;
    work.comp_parent.clear();
    work.comp_head.clear();
    work.comp_queues_alive.clear();
    work.comp_role.clear();
    work.comp_exhausted.clear();
    for (const std::uint32_t seed : work.starts) {
        if (work.holed[seed] != rim_cur) continue;
        const std::uint32_t comp = clusters++;
        if (work.comp_queues.size() < clusters) work.comp_queues.emplace_back();
        auto& q = work.comp_queues[comp];
        q.clear();
        q.push_back(seed);
        work.holed[seed] = base_tag + comp;
        std::uint8_t role = pour.pin_role[seed];
        for (std::size_t head = 0; head < q.size(); ++head) {
            const std::size_t cur = q[head];
            const Nm col = static_cast<Nm>(cur) % picture.columns, row = static_cast<Nm>(cur) / picture.columns;
            for (std::size_t side = 0; side < step_x.size(); ++side) {
                const Nm nc = col + step_x[side], nr = row + step_y[side];
                if (nc < 0 || nr < 0 || nc >= picture.columns || nr >= picture.rows) continue;
                const std::size_t next = static_cast<std::size_t>(nr * picture.columns + nc);
                if (work.holed[next] != rim_cur) continue;
                work.holed[next] = base_tag + comp;
                role |= pour.pin_role[next];
                q.push_back(static_cast<std::uint32_t>(next));
            }
        }
        work.comp_parent.push_back(comp);
        work.comp_head.push_back(0);
        work.comp_queues_alive.push_back(1);
        work.comp_role.push_back(role);
        work.comp_exhausted.push_back(0);
    }
    if (clusters < 2) return true;
    const auto find_root = [&](std::uint32_t x) {
        while (work.comp_parent[x] != x) {
            work.comp_parent[x] = work.comp_parent[work.comp_parent[x]];
            x = work.comp_parent[x];
        }
        return x;
    };
    std::uint32_t distinct = clusters;
    std::uint32_t alive = clusters;
    bool any_exhausted_pin = false;
    while (distinct > 1 && alive > 1) {
        for (std::uint32_t c = 0; c < clusters && distinct > 1 && alive > 1; ++c) {
            auto& q = work.comp_queues[c];
            if (work.comp_head[c] >= q.size()) continue;
            const std::size_t cur = q[work.comp_head[c]++];
            std::uint32_t rc = find_root(c);
            const Nm col = static_cast<Nm>(cur) % picture.columns, row = static_cast<Nm>(cur) / picture.columns;
            for (std::size_t side = 0; side < step_x.size(); ++side) {
                const Nm nc = col + step_x[side], nr = row + step_y[side];
                if (nc < 0 || nr < 0 || nc >= picture.columns || nr >= picture.rows) continue;
                const std::size_t next = static_cast<std::size_t>(nr * picture.columns + nc);
                if (!picture.copper[next] || pour.blocked[next] > 0) continue;
                const std::uint32_t tag = work.holed[next];
                if (tag == cut_cur) continue;
                if (tag < base_tag) {
                    work.holed[next] = base_tag + c;
                    work.comp_role[rc] |= pour.pin_role[next];
                    q.push_back(static_cast<std::uint32_t>(next));
                } else {
                    const std::uint32_t ro = find_root(tag - base_tag);
                    if (ro != rc) {
                        work.comp_parent[ro] = rc;
                        work.comp_role[rc] |= work.comp_role[ro];
                        work.comp_queues_alive[rc] += work.comp_queues_alive[ro];
                        if (!work.comp_exhausted[ro]) --alive;
                        --distinct;
                        if (distinct == 1) return true;
                    }
                }
            }
            if (work.comp_head[c] == q.size()) {
                rc = find_root(c);
                --work.comp_queues_alive[rc];
                if (work.comp_queues_alive[rc] == 0) {
                    work.comp_exhausted[rc] = 1;
                    --alive;
                    if (work.comp_role[rc] != 0) any_exhausted_pin = true;
                }
            }
        }
    }
    if (distinct == 1 || !any_exhausted_pin) return true;
    const auto pin_in_surviving = [&](const Pin& pin) {
        for (const std::size_t at : pin.cells) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            const std::uint32_t tag = work.holed[at];
            if (tag == cut_cur) continue;
            if (tag < base_tag || !work.comp_exhausted[find_root(tag - base_tag)]) return true;
        }
        return false;
    };
    bool surviving_holds_all = (alive == 1);
    if (surviving_holds_all) {
        for (const Pin& pin : pour.pins) {
            if (pin.amps == 0 || pin.cells.empty()) continue;
            if (!pin_in_surviving(pin)) {
                surviving_holds_all = false;
                break;
            }
        }
        if (surviving_holds_all) return true;
    }
    for (std::uint32_t c = 0; c < clusters; ++c) {
        if (find_root(c) != c || !work.comp_exhausted[c] || work.comp_role[c] == 0) continue;
        bool holds_all = true;
        for (const Pin& pin : pour.pins) {
            if (pin.amps == 0 || pin.cells.empty()) continue;
            bool in_comp = false;
            for (const std::size_t at : pin.cells) {
                if (!picture.copper[at] || pour.blocked[at] > 0) continue;
                const std::uint32_t tag = work.holed[at];
                if (tag >= base_tag && find_root(tag - base_tag) == c) {
                    in_comp = true;
                    break;
                }
            }
            if (!in_comp) {
                holds_all = false;
                break;
            }
        }
        if (holds_all) return true;
    }
    return false;
}

bool PourGuard::parallel_zero_reroute_safe(const Item& block) {
    Scratch& work = scratch_;
    std::vector<std::size_t>& block_pours = work.block_pours;
    std::vector<std::size_t>& block_groups = work.block_groups;
    block_pours.clear();
    block_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        const Pour& pour = pours_[pour_idx];
        if (!pour.parallel || !touches(pour, block)) continue;
        block_pours.push_back(pour_idx);
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) block_groups.push_back(*judge.group);
    }
    if (block_pours.empty()) return true;
    std::sort(block_groups.begin(), block_groups.end());
    block_groups.erase(std::unique(block_groups.begin(), block_groups.end()), block_groups.end());
    for (const std::size_t pour_idx : block_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : block_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    if (work.pour_cells.size() < pours_.size()) {
        work.pour_cells.resize(pours_.size());
        work.pour_cell_stamp.assign(pours_.size(), 0);
        work.pour_cell_epoch = 0;
    }
    if (++work.pour_cell_epoch == 0) {
        std::fill(work.pour_cell_stamp.begin(), work.pour_cell_stamp.end(), 0);
        work.pour_cell_epoch = 1;
    }
    const std::uint32_t cell_epoch = work.pour_cell_epoch;
    bool any_cells = false;
    std::vector<std::pair<std::int32_t, std::size_t>>& crossed = work.crossing;
    for (const std::size_t pour_idx : block_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = pierced(pour.picture, block, pour.reach);
        cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
        std::sort(cells.begin(), cells.end());
        if (cells.empty()) continue;
        if (!keeps_connectivity(pour, cells)) return false;
        for (const Judge& judge : pour.judges) {
            if (judge.group.has_value() || judge.twin) continue;
            crossed.clear();
            for (const std::size_t at : cells) cuts(pour, judge, at, crossed);
            std::sort(crossed.begin(), crossed.end());
            std::size_t crossing = static_cast<std::size_t>(
                std::unique(crossed.begin(), crossed.end(), [](const auto& one, const auto& other) { return one.first == other.first; }) - crossed.begin());
            for (const auto& [from, to] : judge.direct)
                if (std::binary_search(cells.begin(), cells.end(), from) || std::binary_search(cells.begin(), cells.end(), to)) ++crossing;
            if (crossing > 0 && judge.flow < judge.need + crossing) return false;
        }
        work.pour_cells[pour_idx] = std::move(cells);
        work.pour_cell_stamp[pour_idx] = cell_epoch;
        any_cells = true;
    }
    if (!any_cells) return true;
    const double eps = constants::parallel_ratio_eps.value;
    for (const std::size_t group_idx : block_groups) {
        const ParallelGroup& group = groups_[group_idx];
        double r_min = 0.0;
        std::size_t total_crossing = 0;
        for (std::size_t li = 0; li < group.legs.size(); ++li) {
            const ParallelLeg& leg = group.legs[li];
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = pour.judges[leg.judge];
            const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
            std::size_t leg_cross = 0;
            if (work.pour_cell_stamp[leg.pour] == cell_epoch) {
                const std::vector<std::size_t>& pcells = work.pour_cells[leg.pour];
                crossed.clear();
                for (const std::size_t at : pcells) cuts(pour, judge, at, crossed);
                std::sort(crossed.begin(), crossed.end());
                std::size_t cross = static_cast<std::size_t>(
                    std::unique(crossed.begin(), crossed.end(), [](const auto& one, const auto& other) { return one.first == other.first; }) - crossed.begin());
                for (const auto& [from, to] : judge.direct)
                    if (std::binary_search(pcells.begin(), pcells.end(), from) || std::binary_search(pcells.begin(), pcells.end(), to)) ++cross;
                leg_cross = std::min(cross, judge.flow);
                total_crossing += leg_cross;
            }
            const std::size_t base_flow = judge.flow - leg_cross;
            r_min += std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
        }
        if (total_crossing > 0 && r_min + eps < 1.0) return false;
    }
    return true;
}

bool PourGuard::keeps_parallel(const Item& drilled, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups) {
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    Scratch& work = scratch_;
    if (work.pour_cells.size() < pours_.size()) {
        work.pour_cells.resize(pours_.size());
        work.pour_cell_stamp.assign(pours_.size(), 0);
        work.pour_cell_epoch = 0;
    }
    if (++work.pour_cell_epoch == 0) {
        std::fill(work.pour_cell_stamp.begin(), work.pour_cell_stamp.end(), 0);
        work.pour_cell_epoch = 1;
    }
    const std::uint32_t cell_epoch = work.pour_cell_epoch;
    bool any_cells = false;
    std::vector<std::pair<std::int32_t, std::size_t>>& crossed = work.crossing;
    std::vector<std::pair<std::size_t, const Judge*>>& mending = work.mending;
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = pierced(pour.picture, drilled, pour.reach);
        cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
        std::sort(cells.begin(), cells.end());
        if (cells.empty()) continue;
        if (!keeps_connectivity(pour, cells)) return false;
        mending.clear();
        for (const Judge& judge : pour.judges) {
            if (judge.group.has_value() || judge.twin) continue;
            crossed.clear();
            for (const std::size_t at : cells) cuts(pour, judge, at, crossed);
            std::sort(crossed.begin(), crossed.end());
            std::size_t crossing = static_cast<std::size_t>(
                std::unique(crossed.begin(), crossed.end(), [](const auto& one, const auto& other) { return one.first == other.first; }) - crossed.begin());
            for (const auto& [from, to] : judge.direct)
                if (std::binary_search(cells.begin(), cells.end(), from) || std::binary_search(cells.begin(), cells.end(), to)) ++crossing;
            if (crossing == 0 || judge.flow >= judge.need + crossing) continue;
            if (judge.flow < judge.need) return false;
            mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
        }
        std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
        for (const auto& [wanted, judge] : mending) {
            bool kept = false, whole = false;
            for (std::size_t widths = 1; widths <= static_cast<std::size_t>(constants::reroute_reach.value) && !kept && !whole; ++widths)
                kept = reroutes(pour, *judge, cells, wanted, widths, whole);
            if (!kept && !whole) kept = reroutes(pour, *judge, cells, wanted, static_cast<std::size_t>(constants::reroute_far.value), whole);
            if (!kept) return false;
        }
        work.pour_cells[pour_idx] = std::move(cells);
        work.pour_cell_stamp[pour_idx] = cell_epoch;
        any_cells = true;
    }
    if (!any_cells) return true;
    const double eps = constants::parallel_ratio_eps.value;
    std::vector<std::size_t>& crossing = work.group_crossing;
    std::vector<std::size_t>& candidates = work.group_candidates;
    for (const std::size_t group_idx : touched_groups) {
        const ParallelGroup& group = groups_[group_idx];
        crossing.assign(group.legs.size(), 0);
        candidates.clear();
        double r_min = 0.0, total_headroom = 0.0;
        std::size_t total_crossing = 0;
        for (std::size_t li = 0; li < group.legs.size(); ++li) {
            const ParallelLeg& leg = group.legs[li];
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = pour.judges[leg.judge];
            const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
            if (work.pour_cell_stamp[leg.pour] == cell_epoch) {
                const std::vector<std::size_t>& pcells = work.pour_cells[leg.pour];
                crossed.clear();
                for (const std::size_t at : pcells) cuts(pour, judge, at, crossed);
                std::sort(crossed.begin(), crossed.end());
                std::size_t cross = static_cast<std::size_t>(
                    std::unique(crossed.begin(), crossed.end(), [](const auto& one, const auto& other) { return one.first == other.first; }) - crossed.begin());
                for (const auto& [from, to] : judge.direct)
                    if (std::binary_search(pcells.begin(), pcells.end(), from) || std::binary_search(pcells.begin(), pcells.end(), to)) ++cross;
                crossing[li] = std::min(cross, judge.flow);
                total_crossing += crossing[li];
            }
            const std::size_t base_flow = judge.flow - crossing[li];
            const double r_leg_min = std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
            const double r_leg_cap = std::min(leg.via_cap, static_cast<double>(judge.flow) * unit);
            const double headroom = std::max(0.0, r_leg_cap - r_leg_min);
            r_min += r_leg_min;
            total_headroom += headroom;
            if (crossing[li] > 0 && headroom > 0.0 && unit > 0.0) candidates.push_back(li);
        }
        if (total_crossing == 0 || r_min + eps >= 1.0) continue;
        if (r_min + total_headroom + eps < 1.0) return false;
        std::sort(candidates.begin(), candidates.end(), [&](std::size_t a, std::size_t b) {
            return group.legs[a].full_need < group.legs[b].full_need;
        });
        double r_post = r_min;
        for (const std::size_t li : candidates) {
            const double deficit = 1.0 - eps - r_post;
            if (deficit <= 0.0) break;
            const ParallelLeg& leg = group.legs[li];
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = pour.judges[leg.judge];
            const double unit = static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need);
            const std::size_t base_flow = judge.flow - crossing[li];
            const double r_leg_min = std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
            const double leg_max_gain = std::max(0.0, std::min(leg.via_cap, static_cast<double>(judge.flow) * unit) - r_leg_min);
            if (leg_max_gain <= 0.0) continue;
            const double want_gain = std::min(deficit, leg_max_gain);
            std::size_t max_wanted = static_cast<std::size_t>(std::ceil(want_gain / unit));
            max_wanted = std::min(max_wanted, crossing[li]);
            if (max_wanted == 0) continue;
            const std::vector<std::size_t>& cells = work.pour_cells[leg.pour];
            std::size_t best_mended = 0;
            bool whole = false;
            for (std::size_t widths = 1; widths <= static_cast<std::size_t>(constants::reroute_reach.value) && best_mended < max_wanted && !whole; ++widths)
                best_mended = std::max(best_mended, reroute_count(pour, judge, cells, max_wanted, widths, whole));
            if (best_mended < max_wanted && !whole)
                best_mended = std::max(best_mended, reroute_count(pour, judge, cells, max_wanted, static_cast<std::size_t>(constants::reroute_far.value), whole));
            const double r_leg_post = std::min(leg.via_cap, static_cast<double>(base_flow + best_mended) * unit);
            r_post += std::max(0.0, r_leg_post - r_leg_min);
        }
        if (r_post + eps < 1.0) return false;
    }
    return true;
}

void PourGuard::cuts(const Pour& pour, const Judge& judge, std::size_t at, std::vector<std::pair<std::int32_t, std::size_t>>& paths) const {
    if (judge.used[at]) {
        paths.emplace_back(judge.path[at], at);
        return;
    }
    const bool source = judge.source_of[at] != none, sink = judge.sink_of[at] != none;
    if (!source && !sink) return;
    const IslandPicture& picture = pour.picture;
    const Nm column = static_cast<Nm>(at) % picture.columns, row = static_cast<Nm>(at) / picture.columns;
    for (std::size_t side = 0; side < step_x.size(); ++side) {
        const Nm next_column = column + step_x[side], next_row = row + step_y[side];
        if (next_column < 0 || next_row < 0 || next_column >= picture.columns || next_row >= picture.rows) continue;
        const std::size_t next = static_cast<std::size_t>(next_row * picture.columns + next_column);
        if (!judge.used[next]) continue;
        if ((source && judge.feeder[next] == static_cast<std::int32_t>(at)) || (sink && judge.outlet[next] == static_cast<std::int32_t>(at))) paths.emplace_back(judge.path[next], next);
    }
}

std::size_t PourGuard::reroute_count(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, std::size_t widths, bool& whole) {
    if (max_wanted == 0) return 0;
    const IslandPicture& picture = pour.picture;
    const Nm columns = picture.columns, rows = picture.rows;
    const std::size_t total_cells = picture.copper.size();
    Scratch& work = scratch_;
    if (work.holed.size() < total_cells) {
        work.holed.assign(total_cells, 0);
        work.hole_stamp = 0;
    }
    if (++work.hole_stamp == 0) {
        std::fill(work.holed.begin(), work.holed.end(), 0);
        work.hole_stamp = 1;
    }
    const std::uint32_t hole_tag = work.hole_stamp;
    for (const std::size_t at : cells) work.holed[at] = hole_tag;
    const auto in_hole = [&](std::size_t at) { return work.holed[at] == hole_tag; };
    Nm low_column = columns, low_row = rows, high_column = -1, high_row = -1;
    for (const std::size_t at : cells) {
        const Nm col = static_cast<Nm>(at) % columns, row = static_cast<Nm>(at) / columns;
        low_column = std::min(low_column, col);
        high_column = std::max(high_column, col);
        low_row = std::min(low_row, row);
        high_row = std::max(high_row, row);
    }
    const Nm reach = static_cast<Nm>(widths) * (std::max(high_column - low_column, high_row - low_row) + 1);
    low_column = std::max<Nm>(0, low_column - reach);
    low_row = std::max<Nm>(0, low_row - reach);
    high_column = std::min(columns - 1, high_column + reach);
    high_row = std::min(rows - 1, high_row + reach);
    whole = low_column == 0 && low_row == 0 && high_column == columns - 1 && high_row == rows - 1;
    const Nm wide = high_column - low_column + 1, tall = high_row - low_row + 1;
    const std::size_t count = static_cast<std::size_t>((wide + 2) * (tall + 2));
    const auto in_window = [&](std::size_t at) -> bool {
        const Nm column = static_cast<Nm>(at) % columns, row = static_cast<Nm>(at) / columns;
        return column >= low_column && column <= high_column && row >= low_row && row <= high_row;
    };
    std::vector<std::size_t>&free_source = work.free_source, &free_sink = work.free_sink;
    free_source.assign(judge.source_room.size(), 0);
    free_sink.assign(judge.sink_room.size(), 0);
    std::vector<std::pair<std::int32_t, std::size_t>>& crossing = work.crossing;
    crossing.clear();
    for (const std::size_t at : cells)
        cuts(pour, judge, at, crossing);
    std::sort(crossing.begin(), crossing.end());
    std::vector<std::size_t>& chain = work.chain;
    std::vector<std::size_t>& cut_cells = work.cut_cells;
    std::vector<std::size_t>& lim_starts = work.lim_starts;
    std::vector<std::size_t>& lim_ends = work.lim_ends;
    cut_cells.clear();
    lim_starts.clear();
    lim_ends.clear();
    for (std::size_t group = 0; group < crossing.size();) {
        std::size_t following = group;
        while (following < crossing.size() && crossing[following].first == crossing[group].first) ++following;
        const std::size_t inside = crossing[group].second, holed = following - group;
        group = following;
        chain.assign(1, inside);
        for (std::int32_t at = judge.feeder[inside]; at != none && judge.used[static_cast<std::size_t>(at)] && in_window(static_cast<std::size_t>(at)) && chain.size() <= count;
             at = judge.feeder[static_cast<std::size_t>(at)])
            chain.push_back(static_cast<std::size_t>(at));
        const bool from_source = judge.feeder[chain.back()] != none && !judge.used[static_cast<std::size_t>(judge.feeder[chain.back()])];
        std::reverse(chain.begin(), chain.end());
        for (std::int32_t at = judge.after[inside]; at != none && in_window(static_cast<std::size_t>(at)) && chain.size() <= count; at = judge.after[static_cast<std::size_t>(at)])
            chain.push_back(static_cast<std::size_t>(at));
        if (chain.size() > count)
            throw RouteError("route: the pour guard's current paths on " + world_.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world_.board().rules.layers[pour.layer].name + " run round in a loop");
        const bool to_sink = judge.after[chain.back()] == none;
        std::size_t begin = chain.size(), end = 0, found = 0;
        for (std::size_t index = 0; index < chain.size(); ++index)
            if (in_hole(chain[index])) {
                begin = std::min(begin, index);
                end = index + 1;
                ++found;
            }
        const bool source_holed = from_source && in_hole(static_cast<std::size_t>(judge.feeder[chain.front()]));
        const bool sink_holed = to_sink && judge.outlet[chain.back()] != none && in_hole(static_cast<std::size_t>(judge.outlet[chain.back()]));
        if (source_holed) begin = 0;
        if (found == 0) end = begin;
        if (sink_holed) end = chain.size();
        found += static_cast<std::size_t>(source_holed) + static_cast<std::size_t>(sink_holed);
        if (found < holed || (begin == 0 && !from_source) || (end == chain.size() && !to_sink)) return 0;
        for (std::size_t index = begin; index < end; ++index)
            if (in_window(chain[index])) cut_cells.push_back(chain[index]);
        if (begin == 0) ++free_source[static_cast<std::size_t>(judge.source_of[static_cast<std::size_t>(judge.feeder[chain.front()])])];
        else lim_starts.push_back(chain[begin - 1]);
        if (end == chain.size()) ++free_sink[static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(judge.outlet[chain.back()])])];
        else lim_ends.push_back(chain[end]);
    }
    for (const auto& [from, to] : judge.direct)
        if (in_hole(from) || in_hole(to)) {
            ++free_source[static_cast<std::size_t>(judge.source_of[from])];
            ++free_sink[static_cast<std::size_t>(judge.sink_of[to])];
        }
    if (work.ov.size() < total_cells) {
        work.ov.resize(total_cells);
        work.ov_stamp.assign(total_cells, 0);
        work.ov_epoch = 0;
    }
    if (++work.ov_epoch == 0) {
        std::fill(work.ov_stamp.begin(), work.ov_stamp.end(), 0);
        work.ov_epoch = 1;
    }
    const std::uint32_t ov_epoch = work.ov_epoch;
    if (work.marks.size() < 2 * total_cells) {
        work.marks.assign(2 * total_cells, Mark{});
        work.queue.assign(2 * total_cells, 0);
        work.stamp = 0;
    }
    const auto clipped_feeder = [&](std::size_t at) -> std::int32_t {
        const std::int32_t f = judge.feeder[at];
        return (f != none && in_window(static_cast<std::size_t>(f))) ? f : none;
    };
    const auto ensure_ov = [&](std::size_t at) -> Overlay& {
        if (work.ov_stamp[at] != ov_epoch) {
            work.ov_stamp[at] = ov_epoch;
            work.ov[at] = Overlay{clipped_feeder(at), static_cast<std::uint8_t>(judge.used[at] != 0 ? 1 : 0), 0, 0};
        }
        return work.ov[at];
    };
    for (const std::size_t at : cut_cells) {
        Overlay& o = ensure_ov(at);
        o.used = 0;
        o.feeder = none;
    }
    for (const std::size_t at : lim_starts) ensure_ov(at).limited_start = 1;
    for (const std::size_t at : lim_ends) {
        Overlay& o = ensure_ov(at);
        o.limited_end = 1;
        o.feeder = none;
    }
    std::vector<std::uint32_t>& starts = work.starts;
    starts.clear();
    for (const std::size_t at : lim_starts) starts.push_back(static_cast<std::uint32_t>(at));
    for (std::size_t slot = 0; slot < judge.from.size(); ++slot) {
        if (free_source[slot] == 0) continue;
        const std::int32_t slot_id = static_cast<std::int32_t>(slot);
        for (const std::size_t at : pour.pins[judge.from[slot]].cells)
            if (judge.source_of[at] == slot_id && in_window(at) && picture.copper[at] && pour.blocked[at] == 0 && !in_hole(at))
                starts.push_back(static_cast<std::uint32_t>(at));
    }
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    std::vector<Mark>& marks = work.marks;
    std::vector<std::uint32_t>& queue = work.queue;
    std::uint32_t& stamp = work.stamp;
    const std::uint32_t unreached = static_cast<std::uint32_t>(2 * total_cells);
    std::size_t mended = 0;
    for (; mended < max_wanted; ++mended) {
        if (++stamp == 0) {
            std::fill(marks.begin(), marks.end(), Mark{});
            stamp = 1;
        }
        const std::uint32_t mark = stamp;
        std::uint32_t head = 0, tail = 0;
        const auto visit = [&](std::uint32_t next, std::uint32_t via) {
            Mark& seen = marks[next];
            if (seen.stamp == mark) return;
            seen.stamp = mark;
            seen.came = via;
            queue[tail++] = next;
        };
        for (const std::uint32_t at : starts) {
            const bool lim_start = work.ov_stamp[at] == ov_epoch && work.ov[at].limited_start != 0;
            if (!lim_start && !(judge.source_of[at] != none && free_source[static_cast<std::size_t>(judge.source_of[at])] > 0)) continue;
            const std::uint32_t leaving = 2 * at + 1;
            visit(leaving, leaving);
        }
        std::uint32_t reached = unreached;
        while (head < tail) {
            const std::uint32_t here = queue[head++], at = here / 2;
            const bool has_ov = work.ov_stamp[at] == ov_epoch;
            const bool from_used = has_ov ? (work.ov[at].used != 0) : (judge.used[at] != 0);
            if (here % 2 == 1) {
                const Nm col = static_cast<Nm>(at) % columns, row = static_cast<Nm>(at) / columns;
                for (std::size_t side = 0; side < step_x.size(); ++side) {
                    const Nm nc = col + step_x[side], nr = row + step_y[side];
                    if (nc < low_column || nc > high_column || nr < low_row || nr > high_row) continue;
                    const std::uint32_t next = static_cast<std::uint32_t>(nr * columns + nc);
                    if (!picture.copper[next] || pour.blocked[next] != 0 || in_hole(next) || judge.source_of[next] != none) continue;
                    const bool next_ov = work.ov_stamp[next] == ov_epoch;
                    const std::int32_t next_feeder = next_ov ? work.ov[next].feeder : judge.feeder[next];
                    if (next_feeder == static_cast<std::int32_t>(at)) continue;
                    const std::int32_t snk = judge.sink_of[next];
                    const bool sink = snk != none;
                    if (sink && free_sink[static_cast<std::size_t>(snk)] == 0) continue;
                    visit(2 * next, here);
                    if (sink || (next_ov && work.ov[next].limited_end != 0)) {
                        reached = 2 * next;
                        break;
                    }
                }
                if (reached != unreached) break;
                const bool from_lim_start = has_ov && work.ov[at].limited_start != 0;
                if (from_used && judge.source_of[at] == none && !from_lim_start) visit(2 * at, here);
            } else {
                if (!from_used) visit(here + 1, here);
                const std::int32_t from_feeder = has_ov ? work.ov[at].feeder : clipped_feeder(at);
                if (from_feeder >= 0) visit(2 * static_cast<std::uint32_t>(from_feeder) + 1, here);
            }
        }
        if (reached == unreached) return mended;
        std::uint32_t origin = reached;
        for (std::uint32_t step = reached; marks[step].came != step; step = marks[step].came) {
            const std::uint32_t before = marks[step].came, at = step / 2, behind = before / 2;
            if (step % 2 == 0 && before % 2 == 1 && at != behind) {
                if (judge.sink_of[at] == none) ensure_ov(at).feeder = static_cast<std::int32_t>(behind);
            } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
                ensure_ov(at).used = 1;
            } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
                ensure_ov(at).used = 0;
            } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
                Overlay& o = ensure_ov(behind);
                if (o.feeder == static_cast<std::int32_t>(at)) o.feeder = none;
            }
            origin = marks[step].came;
        }
        const std::uint32_t start = origin / 2, end = reached / 2;
        if (work.ov_stamp[start] == ov_epoch && work.ov[start].limited_start != 0) work.ov[start].limited_start = 0;
        else --free_source[static_cast<std::size_t>(judge.source_of[start])];
        if (work.ov_stamp[end] == ov_epoch && work.ov[end].limited_end != 0) work.ov[end].limited_end = 0;
        else --free_sink[static_cast<std::size_t>(judge.sink_of[end])];
    }
    return mended;
}

bool PourGuard::reroutes(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t wanted, std::size_t widths, bool& whole) {
    return reroute_count(pour, judge, cells, wanted, widths, whole) >= wanted;
}

void PourGuard::cut(const Pour& pour, Judge& judge) const {
    const IslandPicture& picture = pour.picture;
    const std::size_t count = picture.copper.size();
    const auto open = [&](std::size_t at) { return picture.copper[at] && pour.blocked[at] == 0; };
    std::vector<std::int32_t> next(count, none);
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.feeder[at] != none && judge.used[static_cast<std::size_t>(judge.feeder[at])]) next[static_cast<std::size_t>(judge.feeder[at])] = static_cast<std::int32_t>(at);
    std::vector<char> keep(count, 0);
    std::fill(judge.emitted.begin(), judge.emitted.end(), 0);
    std::fill(judge.absorbed.begin(), judge.absorbed.end(), 0);
    std::size_t flow = 0;
    for (std::size_t start = 0; start < count; ++start) {
        if (!judge.used[start] || judge.feeder[start] == none || judge.used[static_cast<std::size_t>(judge.feeder[start])]) continue;
        const std::size_t source = static_cast<std::size_t>(judge.feeder[start]);
        bool whole = judge.source_of[source] != none && open(source);
        std::size_t last = start;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) {
            const std::size_t cell = static_cast<std::size_t>(at);
            whole = whole && open(cell) && judge.source_of[cell] == none && judge.sink_of[cell] == none;
            last = cell;
        }
        const std::int32_t outlet = judge.outlet[last];
        whole = whole && outlet != none && judge.sink_of[static_cast<std::size_t>(outlet)] != none && open(static_cast<std::size_t>(outlet));
        if (!whole) continue;
        const std::size_t src_slot = static_cast<std::size_t>(judge.source_of[source]), snk_slot = static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(outlet)]);
        if (judge.emitted[src_slot] >= judge.source_room[src_slot] || judge.absorbed[snk_slot] >= judge.sink_room[snk_slot]) continue;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) keep[static_cast<std::size_t>(at)] = 1;
        ++judge.emitted[src_slot];
        ++judge.absorbed[snk_slot];
        ++flow;
    }
    for (std::size_t at = 0; at < count; ++at)
        if (!keep[at]) {
            if (judge.used[at] || judge.feeder[at] != none || judge.outlet[at] != none) judge.wrote.push_back(at);
            judge.used[at] = 0;
            judge.feeder[at] = none;
            judge.outlet[at] = none;
        }
    judge.direct.erase(std::remove_if(judge.direct.begin(), judge.direct.end(),
                                      [&](const std::pair<std::size_t, std::size_t>& unit) {
                                          const bool gone = !open(unit.first) || !open(unit.second) || judge.source_of[unit.first] == none || judge.sink_of[unit.second] == none ||
                                                            judge.emitted[static_cast<std::size_t>(judge.source_of[unit.first])] >= judge.source_room[static_cast<std::size_t>(judge.source_of[unit.first])] ||
                                                            judge.absorbed[static_cast<std::size_t>(judge.sink_of[unit.second])] >= judge.sink_room[static_cast<std::size_t>(judge.sink_of[unit.second])];
                                          if (gone) {
                                              judge.wrote.insert(judge.wrote.end(), {unit.first, unit.second});
                                              return true;
                                          }
                                          ++judge.emitted[static_cast<std::size_t>(judge.source_of[unit.first])];
                                          ++judge.absorbed[static_cast<std::size_t>(judge.sink_of[unit.second])];
                                          ++flow;
                                          return false;
                                      }),
                       judge.direct.end());
    judge.flow = flow;
}

void PourGuard::label(Judge& judge) const {
    const std::size_t count = judge.used.size();
    std::vector<std::int32_t>& next = judge.after;
    next.assign(count, none);
    judge.path.assign(count, none);
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.feeder[at] != none && judge.used[static_cast<std::size_t>(judge.feeder[at])]) next[static_cast<std::size_t>(judge.feeder[at])] = static_cast<std::int32_t>(at);
    std::int32_t serial = 0;
    for (std::size_t start = 0; start < count; ++start) {
        if (!judge.used[start] || judge.feeder[start] == none || judge.used[static_cast<std::size_t>(judge.feeder[start])]) continue;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) judge.path[static_cast<std::size_t>(at)] = serial;
        ++serial;
    }
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.path[at] == none) {
            judge.wrote.push_back(at);
            judge.used[at] = 0;
            judge.feeder[at] = none;
            judge.outlet[at] = none;
            next[at] = none;
        }
}

void PourGuard::augment(const Pour& pour, Judge& judge, std::size_t goal) {
    const IslandPicture& picture = pour.picture;
    const std::size_t count = picture.copper.size();
    const auto open = [&](std::size_t at) { return picture.copper[at] && pour.blocked[at] == 0; };
    std::vector<std::size_t> sources;
    bool sinking = false;
    for (std::size_t at = 0; at < count; ++at) {
        if (judge.source_of[at] != none && open(at)) sources.push_back(at);
        sinking = sinking || (judge.sink_of[at] != none && open(at));
    }
    if (sources.empty() || !sinking) {
        judge.maxed = true;
        return;
    }
    if (came_.size() < 2 * count) {
        came_.assign(2 * count, 0);
        stamps_.assign(2 * count, 0);
        line_.assign(2 * count, 0);
    }
    const auto node = [](std::size_t at, bool leaving) { return 2 * at + (leaving ? 1 : 0); };
    const std::array<std::ptrdiff_t, 4> offsets{1, static_cast<std::ptrdiff_t>(picture.columns), -1, -static_cast<std::ptrdiff_t>(picture.columns)};
    while (judge.flow < goal) {
        if (++stamp_ == 0) {
            std::fill(stamps_.begin(), stamps_.end(), 0);
            stamp_ = 1;
        }
        std::size_t head = 0, tail = 0;
        for (const std::size_t at : sources) {
            const std::size_t slot = static_cast<std::size_t>(judge.source_of[at]);
            if (judge.emitted[slot] >= judge.source_room[slot]) continue;
            stamps_[node(at, true)] = stamp_;
            came_[node(at, true)] = static_cast<std::uint32_t>(node(at, true));
            line_[tail++] = static_cast<std::uint32_t>(node(at, true));
        }
        if (tail == 0) {
            judge.maxed = true;
            return;
        }
        std::size_t reached = 2 * count;
        const auto visit = [&](std::size_t next, std::size_t via) {
            if (stamps_[next] == stamp_) return;
            stamps_[next] = stamp_;
            came_[next] = static_cast<std::uint32_t>(via);
            line_[tail++] = static_cast<std::uint32_t>(next);
        };
        while (head < tail && reached == 2 * count) {
            const std::size_t here = line_[head++];
            const std::size_t at = here / 2;
            if (here % 2 == 1) {
                for (std::size_t side = 0; side < offsets.size(); ++side) {
                    if (((pour.sides[at] >> side) & 1u) == 0) continue;
                    const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
                    if (!open(next) || judge.source_of[next] != none || judge.feeder[next] == static_cast<std::int32_t>(at)) continue;
                    const std::int32_t slot = judge.sink_of[next];
                    if (slot != none && judge.absorbed[static_cast<std::size_t>(slot)] >= judge.sink_room[static_cast<std::size_t>(slot)]) continue;
                    visit(node(next, false), here);
                    if (slot != none) {
                        reached = node(next, false);
                        break;
                    }
                }
                if (judge.used[at] && judge.source_of[at] == none) visit(node(at, false), here);
            } else {
                if (!judge.used[at]) visit(node(at, true), here);
                if (judge.feeder[at] != none) visit(node(static_cast<std::size_t>(judge.feeder[at]), true), here);
            }
        }
        if (reached == 2 * count) {
            judge.maxed = true;
            judge.neck.clear();
            for (std::size_t at = 0; at < count; ++at)
                if (judge.used[at] && stamps_[node(at, false)] == stamp_ && stamps_[node(at, true)] != stamp_) judge.neck.push_back(at);
            return;
        }
        const std::size_t end = reached / 2, last = came_[reached] / 2;
        std::size_t origin = reached;
        for (std::size_t step = reached; came_[step] != step; step = came_[step]) {
            const std::size_t before = came_[step], at = step / 2, behind = before / 2;
            judge.wrote.insert(judge.wrote.end(), {at, behind});
            if (step % 2 == 0 && before % 2 == 1 && at != behind) {
                if (judge.sink_of[at] == none) judge.feeder[at] = static_cast<std::int32_t>(behind);
            } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
                judge.used[at] = 1;
            } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
                judge.used[at] = 0;
            } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
                if (judge.feeder[behind] == static_cast<std::int32_t>(at)) judge.feeder[behind] = none;
            }
            origin = came_[step];
        }
        judge.wrote.insert(judge.wrote.end(), {last, end});
        if (judge.source_of[last] != none) judge.direct.emplace_back(last, end);
        else judge.outlet[last] = static_cast<std::int32_t>(end);
        ++judge.emitted[static_cast<std::size_t>(judge.source_of[origin / 2])];
        ++judge.absorbed[static_cast<std::size_t>(judge.sink_of[end])];
        ++judge.flow;
    }
}

}
