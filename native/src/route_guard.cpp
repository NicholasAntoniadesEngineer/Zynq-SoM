#include "schgen/route_guard.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_pair.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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
constexpr std::uint8_t dir_none = 2u + 2u;
constexpr std::uint8_t dir_n = 2u + 1u;
constexpr std::uint8_t dir_mask = static_cast<std::uint8_t>((std::uint8_t{1} << (2u + 1u)) - 1u);
constexpr std::uint8_t cell_open = static_cast<std::uint8_t>(std::uint8_t{1} << (2u + 1u));
constexpr std::uint8_t cell_used = static_cast<std::uint8_t>(cell_open << 1u);
constexpr std::uint8_t cell_lim_start = static_cast<std::uint8_t>(cell_used << 1u);
constexpr std::uint8_t cell_lim_end = static_cast<std::uint8_t>(cell_lim_start << 1u);
constexpr std::uint8_t cell_sink = static_cast<std::uint8_t>(cell_lim_end << 1u);
constexpr std::uint8_t role_feed = 1u;
constexpr std::uint8_t role_draw = 2u;
constexpr std::uint8_t role_anchor = static_cast<std::uint8_t>(std::uint8_t{1} << 2u);
constexpr std::size_t touch_mask_overflow = static_cast<std::size_t>(std::numeric_limits<std::uint64_t>::digits - 1);
constexpr std::uint64_t touch_overflow_bit = std::uint64_t{1} << touch_mask_overflow;

constexpr std::uint64_t touch_bit(std::size_t index) {
    return std::uint64_t{1} << (index < touch_mask_overflow ? index : touch_mask_overflow);
}

std::uint8_t dir_from_delta(std::ptrdiff_t delta, std::ptrdiff_t span) {
    if (delta == 1) return 0u;
    if (delta == span) return 1u;
    if (delta == -1) return 2u;
    return dir_n;
}

bool drilled_item(const Item& item) { return item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last); }

double drill_amps(const Item& item, Nm fallback_drill) {
    const Nm drill = item.drill > 0 ? item.drill : fallback_drill;
    return drill > 0 ? via_amps(drill) : 0.0;
}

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
    Nm widest_probe = widest;
    if (spare_) {
        if (!board.pairs.empty()) {
            const Nm pair_margin = static_cast<Nm>(constants::pair_via_margin.value);
            for (const auto& [first_net, second_net] : board.pairs) {
                for (const int pnet : {first_net, second_net}) {
                    if (pnet < 0 || static_cast<std::size_t>(pnet) >= board.nets.size()) continue;
                    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pnet)].net_class];
                    const ViaKind& kind = board.rules.vias[entry.via];
                    const Nm apart_by = std::max({kind.pad + entry.clearance, kind.drill + board.rules.hole_spacing, (kind.drill + kind.pad) / 2 + board.rules.hole_clearance}) + pair_margin;
                    widest_probe = std::max(widest_probe, apart_by + kind.pad);
                }
            }
        }
        const Nm block_side = static_cast<Nm>(constants::verdict_block.value) * coarse;
        widest_probe += 2 * static_cast<Nm>(std::ceil(static_cast<double>(block_side) * constants::diagonal_share.value));
    }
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
        const std::size_t slack = cells_for(static_cast<Nm>(std::ceil(static_cast<double>(widest_probe + 2 * reach) / constants::diagonal_share.value)), coarse) + 2;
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
                    const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(side.load->net)].net_class].via];
                    double direct_amps = 0.0;
                    for (const Item* item : side.load->drills) {
                        if (item->first > layer || layer > item->last) continue;
                        const std::vector<std::size_t> under = islands.under(*item);
                        if (std::find(under.begin(), under.end(), island) == under.end()) continue;
                        direct_amps += drill_amps(*item, kind.drill);
                    }
                    pin.has_direct = side.has_direct;
                    pin.settled = side.has_direct && direct_amps >= std::abs(side.load->amps);
                    pin.landed = pin.settled;
                    pin.band = side.cells;
                    pin.cells = side.cells;
                    (group == &feeds ? feed_pins : draw_pins).push_back(pour.pins.size());
                    pour.pins.push_back(std::move(pin));
                }
            pour.reach = reach;
            pour.copper = on.copper;
            pour.least = least;
            pour.slack = slack;
            pour.inner = inner;
            const auto share_it = shares.find(pour.net);
            pour.share_ratio = (share_it != shares.end() && share_it->second < 1.0) ? std::max(0.0, share_it->second) : 1.0;
            pour.feed_pins = feed_pins;
            pour.draw_pins = draw_pins;
            pour.picture = picture_of(island);
            const IslandPicture& picture = pour.picture;
            pour.bound = {picture.origin.x, picture.origin.y, picture.origin.x + picture.columns * picture.step, picture.origin.y + picture.rows * picture.step};
            pour.blocked.assign(picture.copper.size(), 0);
            pour.sides.assign(picture.copper.size(), 0);
            pour.pin_role.assign(picture.copper.size(), 0);
            for (const Pin& pin : pour.pins) {
                const std::uint8_t bit = pin.amps > 0 ? role_feed : (pin.amps < 0 ? role_draw : std::uint8_t{0});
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
            const auto judge = [&](const std::vector<std::size_t>& from, const std::vector<std::size_t>& to, double amps, CutKind kind, std::size_t pin_pad) {
                const Nm full = width_for(amps, on.copper, inner);
                const Nm needs = pour.share_ratio < 1.0 ? static_cast<Nm>(std::ceil(static_cast<double>(full) * pour.share_ratio)) : full;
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
            const auto add_part_judges = [&](const std::vector<std::size_t>& side_pins, CutKind kind, bool is_feed) {
                std::map<std::string, std::vector<std::size_t>> by_part;
                for (const std::size_t idx : side_pins) {
                    if (pour.pins[idx].pads.empty()) continue;
                    const std::string& owner = world_.item(pour.pins[idx].pads.front()).owner;
                    const std::size_t dot = owner.find('.');
                    if (dot == std::string::npos || dot == 0) continue;
                    by_part[owner.substr(0, dot)].push_back(idx);
                }
                for (const auto& [part, group] : by_part) {
                    if (group.size() < 2) continue;
                    double part_amps = 0.0;
                    std::size_t min_pad_id = std::numeric_limits<std::size_t>::max();
                    for (const std::size_t idx : group) {
                        part_amps += std::abs(pour.pins[idx].amps);
                        for (const std::size_t pad_id : pour.pins[idx].pads) min_pad_id = std::min(min_pad_id, pad_id);
                    }
                    if (min_pad_id == std::numeric_limits<std::size_t>::max()) min_pad_id = 0;
                    if (is_feed) judge(group, draw_pins, std::min(part_amps, drawn), kind, min_pad_id);
                    else judge(feed_pins, group, std::min(part_amps, fed), kind, min_pad_id);
                }
            };
            add_part_judges(feed_pins, CutKind::part_feed, true);
            add_part_judges(draw_pins, CutKind::part_draw, false);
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
            pour.judge_touch_mask.assign(picture.copper.size(), 0);
            for (std::size_t ji = 0; ji < pour.judges.size(); ++ji) {
                const Judge& one = pour.judges[ji];
                const std::uint64_t bit = touch_bit(ji);
                for (std::size_t at = 0; at < picture.copper.size(); ++at)
                    if (one.used[at] || one.source_of[at] != none || one.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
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
                parallel_nets_.insert(pour.net);
                judge.group = group_idx;
                group.amps = std::max(group.amps, judge.amps);
                group.legs.push_back({pi, ji, judge.full_need, 0.0});
            }
            compute_via_caps(group, false);
            groups_.push_back(std::move(group));
        }
    }
}

const PourGuard::Judge& PourGuard::leg_judge(const ParallelLeg& leg) const {
    const Pour& pour = pours_[leg.pour];
    return leg.merged ? pour.merged_judges[leg.judge] : pour.judges[leg.judge];
}

void PourGuard::rebuild_merged_groups() const {
    merged_groups_.clear();
    using GroupKey = std::tuple<int, CutKind, std::size_t>;
    std::map<GroupKey, std::vector<std::pair<std::size_t, std::size_t>>> grouped;
    for (std::size_t pi = 0; pi < pours_.size(); ++pi) {
        Pour& pour = pours_[pi];
        if (!pour.parallel) continue;
        for (std::size_t mji = 0; mji < pour.merged_judges.size(); ++mji) {
            Judge& mj = pour.merged_judges[mji];
            mj.group = std::nullopt;
            grouped[{pour.net, mj.kind, mj.pin_pad}].emplace_back(pi, mji);
        }
    }
    for (const auto& [key, members] : grouped) {
        std::set<std::size_t> distinct_layers;
        for (const auto& [pi, mji] : members) distinct_layers.insert(pours_[pi].layer);
        if (distinct_layers.size() < 2) continue;
        const std::size_t group_idx = merged_groups_.size();
        ParallelGroup group;
        group.net = std::get<0>(key);
        group.kind = std::get<1>(key);
        group.pin_pad = std::get<2>(key);
        for (const auto& [pi, mji] : members) {
            Pour& pour = pours_[pi];
            Judge& mj = pour.merged_judges[mji];
            mj.group = group_idx;
            group.amps = std::max(group.amps, mj.amps);
            group.legs.push_back({pi, mji, mj.full_need, 0.0, true});
        }
        compute_via_caps(group, true);
        merged_groups_.push_back(std::move(group));
    }
}

void PourGuard::compute_via_caps(ParallelGroup& group, bool routed) const {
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
        const Judge& judge = leg_judge(leg);
        const Islands& islands = *island_refs_.at(pour.layer);
        legs_at[{pour.layer, pour.island}].push_back(li);
        const double r_leg = leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        r_cu_layer[pour.layer] += r_leg;
        const auto check_side = [&](const std::vector<std::size_t>& side, std::vector<Box>& boxes, bool& direct_flag, bool& any_flag) {
            if (side.empty()) {
                const auto found = load_by_pad.find(judge.pin_pad);
                if (found == load_by_pad.end()) return;
                for (const Item* pad : found->second->pads) boxes.push_back(pad->shape.bound());
                for (const Item* d : found->second->drills) {
                    if (d->first > pour.layer || pour.layer > d->last) continue;
                    const std::vector<std::size_t> under = islands.under(*d);
                    if (std::find(under.begin(), under.end(), pour.island) != under.end()) {
                        direct_flag = true;
                        any_flag = true;
                        break;
                    }
                }
                return;
            }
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
    const auto check_single_judge = [&](const Pour& pour, const Judge& judge) {
        if (judge.group.has_value()) return;
        const Nm step = pour.picture.step, needs = static_cast<Nm>(judge.need) * step, has = static_cast<Nm>(judge.flow) * step;
        if (has >= needs + spare) return;
        PourShortfall gap{pour.net, pour.layer, needs + spare, has, {}};
        for (const std::size_t at : judge.neck) gap.neck.push_back(pour.picture.centre(at));
        out.push_back(std::move(gap));
    };
    for (const Pour& pour : pours_) {
        for (const Judge& judge : pour.judges) check_single_judge(pour, judge);
        for (const Judge& judge : pour.merged_judges) check_single_judge(pour, judge);
    }
    const double eps = constants::parallel_ratio_eps.value;
    const auto check_group = [&](const ParallelGroup& group) {
        if (group.legs.empty()) return;
        double combined = 0.0, best_r = -1.0, worst_r = std::numeric_limits<double>::infinity();
        std::size_t ref_idx = 0;
        std::optional<std::size_t> neck_idx;
        for (std::size_t li = 0; li < group.legs.size(); ++li) {
            const ParallelLeg& leg = group.legs[li];
            const Pour& pour = pours_[leg.pour];
            const Judge& judge = leg_judge(leg);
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
        if (combined + eps >= req_ratio) return;
        const Nm has_eff = static_cast<Nm>(std::floor(combined * static_cast<double>(needs_ref)));
        PourShortfall gap{group.net, pours_[ref_leg.pour].layer, needs_ref + spare, has_eff, {}};
        if (neck_idx) {
            const ParallelLeg& weak = group.legs[*neck_idx];
            const Pour& weak_pour = pours_[weak.pour];
            for (const std::size_t at : leg_judge(weak).neck) gap.neck.push_back(weak_pour.picture.centre(at));
        }
        out.push_back(std::move(gap));
    };
    for (const ParallelGroup& group : groups_) check_group(group);
    for (const ParallelGroup& group : merged_groups_) check_group(group);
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
    if (judge.from.empty() && !judge.merged_cells.empty()) {
        for (const std::size_t at : judge.merged_cells) judge.source_of[at] = 0;
    } else {
        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
            for (const std::size_t at : pour.pins[judge.from[slot]].cells) judge.source_of[at] = static_cast<std::int32_t>(slot);
    }
    if (judge.to.empty() && !judge.merged_cells.empty()) {
        for (const std::size_t at : judge.merged_cells)
            if (judge.source_of[at] == none) judge.sink_of[at] = 0;
    } else {
        for (std::size_t slot = 0; slot < judge.to.size(); ++slot)
            for (const std::size_t at : pour.pins[judge.to[slot]].cells)
                if (judge.source_of[at] == none) judge.sink_of[at] = static_cast<std::int32_t>(slot);
    }
}

void PourGuard::share(const Pour& pour, Judge& judge) const {
    const auto rooms = [&](const std::vector<std::size_t>& side, std::vector<std::size_t>& room) {
        room.clear();
        if (side.empty()) {
            if (!judge.merged_cells.empty()) room.push_back(judge.cap);
            return;
        }
        double whole = 0;
        for (const std::size_t pin : side) whole += std::abs(pour.pins[pin].amps);
        for (const std::size_t pin : side)
            room.push_back(pour.pins[pin].landed ? judge.cap
                                                 : std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(static_cast<double>(judge.cap) * std::abs(pour.pins[pin].amps) / whole))));
    };
    rooms(judge.from, judge.source_room);
    rooms(judge.to, judge.sink_room);
}

bool PourGuard::reland(Pour& pour, std::vector<char>& moved, std::vector<char>& pin_changed, bool& anchors_changed, bool& merged_changed) const {
    pin_changed.assign(pour.pins.size(), 0);
    anchors_changed = false;
    merged_changed = false;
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
        std::vector<std::size_t> landed;
        double landed_amps = 0.0;
        double target_amps = std::abs(pin.amps);
        const auto found = pin.pads.empty() ? holding.end() : holding.find(pin.pads.front());
        if (found != holding.end()) {
            target_amps = std::max(target_amps, std::abs(found->second->amps));
            for (const Item* item : found->second->drills) {
                if (item->first > pour.layer || pour.layer > item->last) continue;
                const std::vector<std::size_t> under = islands.under(*item);
                if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
                landed_amps += drill_amps(*item, kind.drill);
                const std::vector<std::size_t> cells = marked(pour.picture, item->shape, coarse);
                landed.insert(landed.end(), cells.begin(), cells.end());
            }
        }
        const bool whole = pin.settled || (!landed.empty() && landed_amps >= target_amps);
        if (landed.empty()) {
            if (pin.settled) continue;
            landed.insert(landed.end(), pin.band.begin(), pin.band.end());
        }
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
    std::vector<std::vector<std::size_t>> new_anchors;
    for (const Join& join : pour.joins) {
        if (!join.applied) continue;
        const Item& item = world_.item(join.id);
        if (!drilled_item(item) || item.first > pour.layer || pour.layer > item.last) continue;
        const std::vector<std::size_t> under = islands.under(item);
        if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
        std::vector<std::size_t> cells = marked(pour.picture, item.shape, coarse);
        if (cells.empty()) continue;
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        new_anchors.push_back(std::move(cells));
    }
    if (new_anchors != pour.anchors) {
        for (const std::vector<std::size_t>& anchor : pour.anchors)
            for (const std::size_t at : anchor) moved[at] = 1;
        for (const std::vector<std::size_t>& anchor : new_anchors)
            for (const std::size_t at : anchor) moved[at] = 1;
        pour.anchors = std::move(new_anchors);
        anchors_changed = true;
        changed = true;
    }
    std::unordered_map<std::size_t, std::size_t> pin_by_pad;
    for (std::size_t pin_idx = 0; pin_idx < pour.pins.size(); ++pin_idx)
        for (const std::size_t pad_id : pour.pins[pin_idx].pads) pin_by_pad[pad_id] = pin_idx;
    struct CandidateLoad {
        const PourLoad* load = nullptr;
        CutKind kind = CutKind::draw;
        std::size_t pin_pad = 0;
        std::vector<std::size_t> cells;
    };
    std::vector<CandidateLoad> candidates;
    double live_fed = 0.0, live_drawn = 0.0;
    const double eps = constants::parallel_ratio_eps.value;
    for (const PourLoad& load : loads) {
        if (load.amps == 0) continue;
        std::vector<std::size_t> real_cells;
        for (const Item* item : load.drills) {
            if (item->first > pour.layer || pour.layer > item->last) continue;
            const std::vector<std::size_t> under = islands.under(*item);
            if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
            const std::vector<std::size_t> cells = marked(pour.picture, item->shape, coarse);
            real_cells.insert(real_cells.end(), cells.begin(), cells.end());
        }
        double max_member_amps = 0.0;
        bool touches_pour_pins = false;
        std::size_t min_pad_id = std::numeric_limits<std::size_t>::max();
        for (const Item* pad : load.pads) {
            const std::size_t pad_id = static_cast<std::size_t>(pad - &world_.item(0));
            min_pad_id = std::min(min_pad_id, pad_id);
            const auto it = pin_by_pad.find(pad_id);
            if (it != pin_by_pad.end()) {
                touches_pour_pins = true;
                max_member_amps = std::max(max_member_amps, std::abs(pour.pins[it->second].amps));
            }
        }
        if (!real_cells.empty() || touches_pour_pins) {
            if (load.amps > 0) live_fed += load.amps;
            else live_drawn += std::abs(load.amps);
        }
        if (real_cells.empty() || min_pad_id == std::numeric_limits<std::size_t>::max()) continue;
        if (std::abs(load.amps) <= max_member_amps * (1.0 + eps)) continue;
        std::sort(real_cells.begin(), real_cells.end());
        real_cells.erase(std::unique(real_cells.begin(), real_cells.end()), real_cells.end());
        candidates.push_back({&load, load.amps < 0 ? CutKind::draw : CutKind::feed, min_pad_id, std::move(real_cells)});
    }
    struct LoadSpec {
        CutKind kind = CutKind::draw;
        std::size_t pin_pad = 0;
        double amps = 0.0;
        Nm full_need = 0;
        std::size_t need = 0, cap = 0;
        std::vector<std::size_t> cells, opposite_pins;
    };
    std::vector<LoadSpec> specs;
    for (CandidateLoad& cand : candidates) {
        const double opp = cand.kind == CutKind::draw ? live_fed : live_drawn;
        const double amps = std::min(std::abs(cand.load->amps), opp);
        const Nm full = width_for(amps, pour.copper, pour.inner);
        const Nm needs = pour.share_ratio < 1.0 ? static_cast<Nm>(std::ceil(static_cast<double>(full) * pour.share_ratio)) : full;
        if (needs <= pour.least) continue;
        const std::vector<std::size_t>& raw_opp = cand.kind == CutKind::draw ? pour.feed_pins : pour.draw_pins;
        std::vector<std::size_t> opp_pins;
        opp_pins.reserve(raw_opp.size());
        for (const std::size_t p : raw_opp) {
            if (pour.pins[p].pads.empty()) continue;
            const auto found = holding.find(pour.pins[p].pads.front());
            if (found != holding.end() && found->second == cand.load) continue;
            opp_pins.push_back(p);
        }
        if (opp_pins.empty()) continue;
        const std::size_t need = cells_for(needs, coarse);
        specs.push_back({cand.kind, cand.pin_pad, amps, full, need, need + pour.slack, std::move(cand.cells), std::move(opp_pins)});
    }
    std::sort(specs.begin(), specs.end(), [](const LoadSpec& a, const LoadSpec& b) {
        return std::tie(a.kind, a.pin_pad) < std::tie(b.kind, b.pin_pad);
    });
    bool same_merged = specs.size() == pour.merged_judges.size();
    for (std::size_t i = 0; same_merged && i < specs.size(); ++i) {
        const LoadSpec& s = specs[i];
        const Judge& j = pour.merged_judges[i];
        const std::vector<std::size_t>& opp = s.kind == CutKind::draw ? j.from : j.to;
        const std::vector<std::size_t>& empty_side = s.kind == CutKind::draw ? j.to : j.from;
        same_merged = j.kind == s.kind && j.pin_pad == s.pin_pad && j.need == s.need && j.cap == s.cap &&
                      j.full_need == s.full_need && empty_side.empty() && opp == s.opposite_pins && j.merged_cells == s.cells;
    }
    if (!same_merged) {
        const std::size_t cell_count = pour.picture.copper.size();
        for (const Judge& old_mj : pour.merged_judges)
            for (std::size_t at = 0; at < cell_count; ++at)
                if (old_mj.used[at] || old_mj.source_of[at] != none || old_mj.sink_of[at] != none) moved[at] = 1;
        pour.merged_judges.clear();
        for (LoadSpec& s : specs) {
            Judge one;
            one.full_need = s.full_need;
            one.amps = s.amps;
            one.kind = s.kind;
            one.pin_pad = s.pin_pad;
            one.need = s.need;
            one.cap = s.cap;
            if (s.kind == CutKind::draw) one.from = std::move(s.opposite_pins);
            else one.to = std::move(s.opposite_pins);
            one.merged_cells = std::move(s.cells);
            one.used.assign(cell_count, 0);
            one.feeder.assign(cell_count, none);
            one.outlet.assign(cell_count, none);
            one.path.assign(cell_count, none);
            one.after.assign(cell_count, none);
            share(pour, one);
            place(pour, one);
            one.emitted.assign(one.from.empty() ? std::size_t{1} : one.from.size(), 0);
            one.absorbed.assign(one.to.empty() ? std::size_t{1} : one.to.size(), 0);
            for (const std::size_t at : one.merged_cells) moved[at] = 1;
            pour.merged_judges.push_back(std::move(one));
        }
        merged_changed = true;
        changed = true;
    }
    if (changed) {
        pour.pin_role.assign(pour.picture.copper.size(), 0);
        for (const Pin& pin : pour.pins) {
            const std::uint8_t bit = pin.amps > 0 ? role_feed : (pin.amps < 0 ? role_draw : std::uint8_t{0});
            if (bit == 0) continue;
            for (const std::size_t at : pin.cells) pour.pin_role[at] |= bit;
        }
        for (const Judge& mj : pour.merged_judges) {
            const std::uint8_t bit = mj.kind == CutKind::feed ? role_feed : role_draw;
            for (const std::size_t at : mj.merged_cells) pour.pin_role[at] |= bit;
        }
        for (const std::vector<std::size_t>& anchor : pour.anchors)
            for (const std::size_t at : anchor) pour.pin_role[at] |= role_anchor;
    }
    return changed;
}

void PourGuard::discover() const {
    for (; seen_ < world_.size(); ++seen_) {
        const Item& item = world_.item(seen_);
        for (Pour& pour : pours_)
            if (item.net == pour.net && item.kind != ItemKind::keepout) pour.joins.push_back({seen_, false});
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

bool PourGuard::settle(Pour& pour) const {
    if (pour.settled == world_.changes()) return true;
    for (const Hole& hole : pour.holes)
        if (world_.present(hole.id) != hole.applied) return false;
    for (const Join& join : pour.joins)
        if (world_.present(join.id) != join.applied) return false;
    pour.settled = world_.changes();
    return true;
}

void PourGuard::refresh(Pour& pour) const {
    if (settle(pour)) return;
    pour.settled = world_.changes();
    bool cutting = false, freeing = false, joined = false;
    std::vector<char> moved(pour.picture.copper.size(), 0);
    std::vector<std::size_t> newly_cut, freed, changed;
    for (Join& join : pour.joins) {
        const bool live = world_.present(join.id);
        if (live == join.applied) continue;
        join.applied = live;
        joined = true;
    }
    std::vector<char> pin_changed;
    bool anchors_changed = false, merged_changed = false;
    const bool landed = joined && reland(pour, moved, pin_changed, anchors_changed, merged_changed);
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
                    freed.push_back(at);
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
        std::uint64_t newly_cut_mask = 0;
        if (cutting)
            for (const std::size_t at : newly_cut) newly_cut_mask |= pour.judge_touch_mask[at];
        const std::size_t cell_count = pour.picture.copper.size();
        const auto rebuild_overflow_cell = [&](std::size_t at) {
            bool any = false;
            for (std::size_t j = touch_mask_overflow; j < pour.judges.size(); ++j) {
                const Judge& other = pour.judges[j];
                if (other.used[at] || other.source_of[at] != none || other.sink_of[at] != none) {
                    any = true;
                    break;
                }
            }
            if (any) pour.judge_touch_mask[at] |= touch_overflow_bit;
            else pour.judge_touch_mask[at] &= ~touch_overflow_bit;
        };
        std::vector<Flow> before;
        const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(pour.picture.columns);
        const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
        const auto refresh_judge = [&](Judge& judge, std::size_t idx, bool is_merged) {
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
                if (!is_merged && idx < touch_mask_overflow) {
                    hit_cut = (newly_cut_mask & touch_bit(idx)) != 0;
                } else if (is_merged || (newly_cut_mask & touch_overflow_bit) != 0) {
                    for (const std::size_t at : newly_cut)
                        if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) {
                            hit_cut = true;
                            break;
                        }
                }
            }
            bool can_grow = judge.flow < judge.cap && (!judge.maxed || freeing || pin_hit);
            if (!pin_hit && !hit_cut && can_grow && judge.maxed && freeing && !judge.s_reachable.empty()) {
                bool touches_s = false;
                for (const std::size_t at : freed) {
                    if (pour.blocked[at] != 0 || !pour.picture.copper[at]) continue;
                    if (judge.source_of[at] != none) {
                        touches_s = true;
                        break;
                    }
                    const std::uint8_t mask = pour.sides[at];
                    for (std::size_t side = 0; side < offsets.size(); ++side) {
                        if (((mask >> side) & 1u) == 0) continue;
                        const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
                        if (judge.s_reachable[nb] != 0) {
                            touches_s = true;
                            break;
                        }
                    }
                    if (touches_s) break;
                }
                can_grow = touches_s;
            }
            if (!pin_hit && !hit_cut && !can_grow) return;
            before.push_back({idx, judge.flow, judge.path, is_merged});
            const std::size_t old_flow = judge.flow;
            if (hit_cut || pin_hit) {
                cut(pour, judge);
                if (judge.flow < old_flow) {
                    judge.maxed = false;
                    judge.s_reachable.clear();
                }
            }
            if (freeing || pin_hit) {
                judge.maxed = false;
                judge.s_reachable.clear();
            }
            if (judge.flow < judge.cap && !judge.maxed) augment(pour, judge, judge.cap);
            if (!judge.wrote.empty() || judge.flow != old_flow) label(judge);
            if (is_merged) return;
            if (pin_hit) {
                if (idx < touch_mask_overflow) {
                    const std::uint64_t bit = touch_bit(idx);
                    for (std::size_t at = 0; at < cell_count; ++at) {
                        if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
                        else pour.judge_touch_mask[at] &= ~bit;
                    }
                } else {
                    for (std::size_t at = 0; at < cell_count; ++at) rebuild_overflow_cell(at);
                }
            } else {
                if (idx < touch_mask_overflow) {
                    const std::uint64_t bit = touch_bit(idx);
                    for (const std::size_t at : judge.wrote) {
                        if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
                        else pour.judge_touch_mask[at] &= ~bit;
                    }
                } else {
                    for (const std::size_t at : judge.wrote) rebuild_overflow_cell(at);
                }
            }
        };
        for (std::size_t idx = 0; idx < pour.judges.size(); ++idx) refresh_judge(pour.judges[idx], idx, false);
        for (std::size_t idx = 0; idx < pour.merged_judges.size(); ++idx) refresh_judge(pour.merged_judges[idx], idx, true);
        forget(pour, before, moved, changed, (pour.judges.empty() && pour.merged_judges.empty()) || anchors_changed || merged_changed);
    }
    bool via_caps_changed = false;
    if (joined && pour.parallel) {
        std::set<std::size_t> affected_groups;
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) affected_groups.insert(*judge.group);
        for (const std::size_t group_idx : affected_groups) {
            ParallelGroup& group = groups_[group_idx];
            std::vector<double> old_caps;
            old_caps.reserve(group.legs.size());
            for (const ParallelLeg& leg : group.legs) old_caps.push_back(leg.via_cap);
            compute_via_caps(group, true);
            for (std::size_t li = 0; li < group.legs.size(); ++li) {
                if (group.legs[li].via_cap != old_caps[li]) {
                    via_caps_changed = true;
                    break;
                }
            }
        }
        rebuild_merged_groups();
    }
    if (pour.parallel && (cutting || freeing || landed || via_caps_changed)) {
        ++parallel_epoch_;
        parallel_verdicts_.clear();
        parallel_block_safe_.clear();
        parallel_group_verdicts_.clear();
        parallel_digest_cuts_.clear();
        parallel_reject_cores_.clear();
    }
}

void PourGuard::forget(Pour& pour, const std::vector<Flow>& before, std::vector<char>& moved, const std::vector<std::size_t>& changed, bool full_reset) const {
    if (pour.tiles.empty()) return;
    const auto clear_all_tiles = [&]() {
        for (Tile& tile : pour.tiles) {
            tile.verdicts.clear();
            tile.block_safe.clear();
            tile.digest_cuts.clear();
            tile.centres = {};
            tile.radius = 0;
        }
    };
    if (full_reset) {
        clear_all_tiles();
        return;
    }
    bool tight_pour = pour.judges.empty() && pour.merged_judges.empty() && pour.anchors.size() > 1;
    bool any_deficit = false;
    for (const auto* list : {&pour.judges, &pour.merged_judges}) {
        for (const Judge& judge : *list) {
            if (judge.flow <= judge.need) tight_pour = true;
            if (judge.flow < judge.need) any_deficit = true;
        }
    }
    bool flow_changed = false;
    for (const Flow& old : before) {
        const Judge& now = old.merged ? pour.merged_judges[old.index] : pour.judges[old.index];
        if (old.flow != now.flow) {
            flow_changed = true;
            break;
        }
    }
    const IslandPicture& picture = pour.picture;
    const bool clear_mode = (!changed.empty() && tight_pour) || flow_changed;
    if (clear_mode && (any_deficit || (pour.judges.empty() && pour.merged_judges.empty()))) {
        clear_all_tiles();
        return;
    }
    if (before.empty()) {
        if (changed.empty()) return;
        std::vector<std::pair<Nm, Nm>> pts;
        pts.reserve(changed.size());
        for (const std::size_t at : changed) pts.emplace_back(static_cast<Nm>(at) % picture.columns, static_cast<Nm>(at) / picture.columns);
        if (clear_mode) {
            for (Tile& tile : pour.tiles) {
                tile.verdicts.clear();
                tile.digest_cuts.clear();
                Box kept_centres{};
                Nm kept_radius = 0;
                bool has_kept = false;
                for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
                    const Site& key = entry->first;
                    const BlockVerdict& verdict = entry->second;
                    bool keep = verdict.safe && verdict.local_only;
                    if (keep) {
                        const Nm range = pour.reach + key.radius, step = picture.step;
                        const Nm low_column = std::max<Nm>(0, floor_of(key.x - range - picture.origin.x, step) - 2);
                        const Nm high_column = std::min(picture.columns - 1, floor_of(key.x + range - picture.origin.x, step) + 2);
                        const Nm low_row = std::max<Nm>(0, floor_of(key.y - range - picture.origin.y, step) - 2);
                        const Nm high_row = std::min(picture.rows - 1, floor_of(key.y + range - picture.origin.y, step) + 2);
                        if (low_column <= high_column && low_row <= high_row) {
                            for (const auto& [col, row] : pts) {
                                if (col >= low_column && col <= high_column && row >= low_row && row <= high_row) {
                                    keep = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (!keep) {
                        entry = tile.block_safe.erase(entry);
                    } else {
                        const Box b{key.x, key.y, key.x, key.y};
                        kept_centres = has_kept ? layout::united(kept_centres, b) : b;
                        kept_radius = has_kept ? std::max(kept_radius, key.radius) : key.radius;
                        has_kept = true;
                        ++entry;
                    }
                }
                tile.centres = kept_centres;
                tile.radius = kept_radius;
            }
            return;
        }
        const auto touched_fast = [&](const Box& centres, Nm radius) {
            const Nm range = pour.reach + radius, step = picture.step;
            const Nm first_column = floor_of(centres.x0 - range - picture.origin.x, step) - 1, last_column = floor_of(centres.x1 + range - picture.origin.x, step) + 1;
            const Nm first_row = floor_of(centres.y0 - range - picture.origin.y, step) - 1, last_row = floor_of(centres.y1 + range - picture.origin.y, step) + 1;
            const Nm grow = static_cast<Nm>(std::max(constants::reroute_reach.value, constants::reroute_far.value)) * (std::max(last_column - first_column, last_row - first_row) + 1) + 1;
            const Nm low_column = std::max<Nm>(0, first_column - grow), high_column = std::min(picture.columns - 1, last_column + grow);
            const Nm low_row = std::max<Nm>(0, first_row - grow), high_row = std::min(picture.rows - 1, last_row + grow);
            if (low_column > high_column || low_row > high_row) return false;
            for (const auto& [col, row] : pts)
                if (col >= low_column && col <= high_column && row >= low_row && row <= high_row) return true;
            return false;
        };
        for (Tile& tile : pour.tiles) {
            if ((tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty()) || !touched_fast(tile.centres, tile.radius)) continue;
            for (auto entry = tile.verdicts.begin(); entry != tile.verdicts.end();) {
                const Site& key = entry->first;
                entry = touched_fast({key.x, key.y, key.x, key.y}, key.radius) ? tile.verdicts.erase(entry) : std::next(entry);
            }
            for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
                const Site& key = entry->first;
                entry = touched_fast({key.x, key.y, key.x, key.y}, key.radius) ? tile.block_safe.erase(entry) : std::next(entry);
            }
            for (auto entry = tile.digest_cuts.begin(); entry != tile.digest_cuts.end();)
                entry = touched_fast(entry->second.centres, 0) ? tile.digest_cuts.erase(entry) : std::next(entry);
        }
        return;
    }
    const std::size_t count = moved.size();
    std::vector<char> local(count), old_hit(count), new_hit(count);
    for (const Flow& old : before) {
        const Judge& now = old.merged ? pour.merged_judges[old.index] : pour.judges[old.index];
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
    const auto sum_box = [&](Nm low_column, Nm high_column, Nm low_row, Nm high_row) -> bool {
        if (low_column > high_column || low_row > high_row) return false;
        const auto at = [&](Nm row, Nm column) { return sum[static_cast<std::size_t>(row) * (columns + 1) + static_cast<std::size_t>(column)]; };
        return at(high_row + 1, high_column + 1) - at(low_row, high_column + 1) - at(high_row + 1, low_column) + at(low_row, low_column) != 0;
    };
    if (clear_mode) {
        for (Tile& tile : pour.tiles) {
            tile.verdicts.clear();
            tile.digest_cuts.clear();
            Box kept_centres{};
            Nm kept_radius = 0;
            bool has_kept = false;
            for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
                const Site& key = entry->first;
                const BlockVerdict& verdict = entry->second;
                bool keep = verdict.safe && verdict.local_only;
                if (keep) {
                    const Nm range = pour.reach + key.radius, step = picture.step;
                    const Nm low_column = std::max<Nm>(0, floor_of(key.x - range - picture.origin.x, step) - 2);
                    const Nm high_column = std::min(picture.columns - 1, floor_of(key.x + range - picture.origin.x, step) + 2);
                    const Nm low_row = std::max<Nm>(0, floor_of(key.y - range - picture.origin.y, step) - 2);
                    const Nm high_row = std::min(picture.rows - 1, floor_of(key.y + range - picture.origin.y, step) + 2);
                    if (sum_box(low_column, high_column, low_row, high_row)) keep = false;
                }
                if (!keep) {
                    entry = tile.block_safe.erase(entry);
                } else {
                    const Box b{key.x, key.y, key.x, key.y};
                    kept_centres = has_kept ? layout::united(kept_centres, b) : b;
                    kept_radius = has_kept ? std::max(kept_radius, key.radius) : key.radius;
                    has_kept = true;
                    ++entry;
                }
            }
            tile.centres = kept_centres;
            tile.radius = kept_radius;
        }
        return;
    }
    const auto touched = [&](const Box& centres, Nm radius) {
        const Nm range = pour.reach + radius, step = picture.step;
        const Nm first_column = floor_of(centres.x0 - range - picture.origin.x, step) - 1, last_column = floor_of(centres.x1 + range - picture.origin.x, step) + 1;
        const Nm first_row = floor_of(centres.y0 - range - picture.origin.y, step) - 1, last_row = floor_of(centres.y1 + range - picture.origin.y, step) + 1;
        const Nm grow = static_cast<Nm>(std::max(constants::reroute_reach.value, constants::reroute_far.value)) * (std::max(last_column - first_column, last_row - first_row) + 1) + 1;
        const Nm low_column = std::max<Nm>(0, first_column - grow), high_column = std::min(picture.columns - 1, last_column + grow);
        const Nm low_row = std::max<Nm>(0, first_row - grow), high_row = std::min(picture.rows - 1, last_row + grow);
        return sum_box(low_column, high_column, low_row, high_row);
    };
    for (Tile& tile : pour.tiles) {
        if ((tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty()) || !touched(tile.centres, tile.radius)) continue;
        for (auto entry = tile.verdicts.begin(); entry != tile.verdicts.end();) {
            const Site& key = entry->first;
            entry = touched({key.x, key.y, key.x, key.y}, key.radius) ? tile.verdicts.erase(entry) : std::next(entry);
        }
        for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
            const Site& key = entry->first;
            entry = touched({key.x, key.y, key.x, key.y}, key.radius) ? tile.block_safe.erase(entry) : std::next(entry);
        }
        for (auto entry = tile.digest_cuts.begin(); entry != tile.digest_cuts.end();)
            entry = touched(entry->second.centres, 0) ? tile.digest_cuts.erase(entry) : std::next(entry);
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

std::vector<std::size_t> PourGuard::pierced_unblocked(const Pour& pour, const Item& hole) const {
    std::vector<std::size_t> cells = pierced(pour.picture, hole, pour.reach);
    cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
    return cells;
}

void PourGuard::fill_pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const {
    cells.clear();
    for (const Item& hole : holes) {
        if (!drilled_item(hole) || !touches(pour, hole)) continue;
        const std::vector<std::size_t> part = pierced(pour.picture, hole, pour.reach);
        for (const std::size_t at : part)
            if (pour.blocked[at] == 0) cells.push_back(at);
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}

void PourGuard::fill_pierced_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const {
    cells.clear();
    for (const Item& hole : holes) {
        if (!drilled_item(hole) || !touches(pour, hole)) continue;
        const std::vector<std::size_t> part = pierced(pour.picture, hole, pour.reach);
        cells.insert(cells.end(), part.begin(), part.end());
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}

std::vector<std::size_t> PourGuard::pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes) const {
    std::vector<std::size_t> cells;
    fill_pierced_unblocked_group(pour, holes, cells);
    return cells;
}

bool PourGuard::admits(const Item& drilled) { return admits_single(drilled); }

bool PourGuard::admits_group(const std::vector<Item>& holes) const {
    if (holes.empty()) return true;
    if (holes.size() == 1) return admits_single(holes.front());
    bool any_drilled = false;
    Nm min_x = std::numeric_limits<Nm>::max(), max_x = std::numeric_limits<Nm>::min();
    Nm min_y = std::numeric_limits<Nm>::max(), max_y = std::numeric_limits<Nm>::min();
    std::size_t min_first = std::numeric_limits<std::size_t>::max(), max_last = 0;
    int common_net = no_net;
    bool same_net = true;
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        if (!any_drilled) {
            common_net = hole.net;
            any_drilled = true;
        } else if (hole.net != common_net) {
            same_net = false;
        }
        min_first = std::min(min_first, hole.first);
        max_last = std::max(max_last, hole.last);
        for (std::uint8_t k = 0; k < hole.shape.count; ++k) {
            const Point pt = hole.shape.core[k];
            min_x = std::min(min_x, pt.x);
            max_x = std::max(max_x, pt.x);
            min_y = std::min(min_y, pt.y);
            max_y = std::max(max_y, pt.y);
        }
    }
    if (!any_drilled) return true;
    const Point c{(min_x + max_x) / 2, (min_y + max_y) / 2};
    Nm env_r = 0, env_drill = 0;
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        for (std::uint8_t k = 0; k < hole.shape.count; ++k) {
            const Nm dist = static_cast<Nm>(std::ceil(length_of(c, hole.shape.core[k])));
            env_r = std::max(env_r, dist + hole.shape.radius);
            env_drill = std::max(env_drill, 2 * dist + hole.drill);
        }
    }
    env_drill = std::max(env_drill, Nm{1});
    const Item env{ItemKind::via, same_net ? common_net : no_net, min_first, max_last, disc(c, env_r), env_drill, {}, 0};
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, env)) continue;
        bool pour_touched = false;
        for (const Item& hole : holes) {
            if (drilled_item(hole) && touches(pour, hole)) {
                pour_touched = true;
                break;
            }
        }
        if (!pour_touched) continue;
        if (pour.parallel) {
            touched_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) touched_groups.push_back(*judge.group);
            continue;
        }
        refresh(pour);
        const Nm side = static_cast<Nm>(constants::verdict_block.value) * pour.picture.step;
        Item block = env;
        block.shape.core[0] = {pour.picture.origin.x + floor_of(c.x - pour.picture.origin.x, side) * side + side / 2,
                               pour.picture.origin.y + floor_of(c.y - pour.picture.origin.y, side) * side + side / 2};
        block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
        const Site block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius};
        Tile& block_tile = tile_of(pour, block_key);
        const auto block_found = block_tile.block_safe.find(block_key);
        bool safe = false;
        if (block_found != block_tile.block_safe.end()) {
            safe = block_found->second.safe;
        } else {
            std::vector<std::size_t> block_cells = pierced(pour.picture, block, pour.reach);
            block_cells.erase(std::remove_if(block_cells.begin(), block_cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), block_cells.end());
            bool local_only = false;
            safe = keeps_zero_reroute(pour, block_cells, &local_only);
            const bool was_empty = block_tile.verdicts.empty() && block_tile.block_safe.empty() && block_tile.digest_cuts.empty();
            block_tile.centres = was_empty ? Box{block_key.x, block_key.y, block_key.x, block_key.y}
                                           : layout::united(block_tile.centres, Box{block_key.x, block_key.y, block_key.x, block_key.y});
            block_tile.radius = was_empty ? block_key.radius : std::max(block_tile.radius, block_key.radius);
            block_tile.block_safe.emplace(block_key, BlockVerdict{safe, local_only});
        }
        if (safe) {
            if (verify_) {
                fill_pierced_unblocked_group(pour, holes, group_cells_scratch_);
                if (!group_cells_scratch_.empty() && !keeps(pour, group_cells_scratch_))
                    throw RouteError("route: the pour guard's cached block-safe verdict for a hole group at " + std::to_string(layout::to_mm(c.x)) + "," +
                                     std::to_string(layout::to_mm(c.y)) + " differs from the verdict judged again");
            }
            continue;
        }
        fill_pierced_unblocked_group(pour, holes, group_cells_scratch_);
        if (group_cells_scratch_.empty()) continue;
        const Site group_key{c.x, c.y, env_r};
        Tile& tile = tile_of(pour, group_key);
        const CutDigest digest = digest_of(group_cells_scratch_);
        const auto cut_found = tile.digest_cuts.find(digest);
        bool kept = false;
        if (cut_found != tile.digest_cuts.end()) {
            kept = cut_found->second.kept;
            if (verify_ && keeps(pour, group_cells_scratch_) != kept)
                throw RouteError("route: the pour guard's cached group cut verdict at " + std::to_string(layout::to_mm(c.x)) + "," +
                                 std::to_string(layout::to_mm(c.y)) + " differs from the verdict judged again");
        } else if (keeps_zero_reroute(pour, group_cells_scratch_)) {
            kept = true;
            cache_digest_cut(tile, pour, digest, group_cells_scratch_, c, env_r, true);
        } else {
            bool single_rejected = false;
            for (const Item& hole : holes) {
                if (!drilled_item(hole) || hole.net == pour.net || !touches(pour, hole)) continue;
                if (!admits_pour_single(pour, hole)) {
                    single_rejected = true;
                    break;
                }
            }
            kept = !single_rejected && keeps(pour, group_cells_scratch_);
            cache_digest_cut(tile, pour, digest, group_cells_scratch_, c, env_r, kept);
        }
        if (!kept) return false;
    }
    if (touched_pours.empty()) return true;
    std::sort(touched_groups.begin(), touched_groups.end());
    touched_groups.erase(std::unique(touched_groups.begin(), touched_groups.end()), touched_groups.end());
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    const auto check_parallel_group = [&](bool kept) {
        if (verify_ && keeps_parallel_with(touched_pours, touched_groups, [&](const Pour& pour) { return pierced_unblocked_group(pour, holes); }) != kept)
            throw RouteError("route: the pour guard's cached parallel group verdict at " + std::to_string(layout::to_mm(c.x)) + "," +
                             std::to_string(layout::to_mm(c.y)) + " differs from the verdict judged again");
        return kept;
    };
    const auto fill_group_key = [&](const std::vector<Item>& group_holes, ParallelGroupKey& key) {
        key.holes.clear();
        for (const Item& hole : group_holes) {
            if (!drilled_item(hole)) continue;
            ParallelHoleKey hk;
            hk.count = static_cast<std::int64_t>(hole.shape.count);
            for (std::uint8_t k = 0; k < hole.shape.count; ++k) hk.core[k] = hole.shape.core[k];
            hk.radius = hole.shape.radius;
            hk.first = static_cast<std::int64_t>(hole.first);
            hk.last = static_cast<std::int64_t>(hole.last);
            hk.net = static_cast<std::int64_t>(parallel_nets_.count(hole.net) != 0 ? hole.net : no_net);
            key.holes.push_back(hk);
        }
        std::sort(key.holes.begin(), key.holes.end());
        key.holes.erase(std::unique(key.holes.begin(), key.holes.end()), key.holes.end());
        key.hash = std::hash<std::string_view>{}(
            std::string_view(reinterpret_cast<const char*>(key.holes.data()),
                             key.holes.size() * sizeof(ParallelHoleKey)));
    };
    const auto combined_digest = [&](const std::vector<std::vector<std::size_t>>& pour_cells, std::uint32_t& total_count) -> CutDigest {
        std::uint64_t h1 = splitmix_gamma.value;
        std::uint64_t h2 = splitmix_second.value;
        total_count = 0;
        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
            const std::vector<std::size_t>& cells = pour_cells[ti];
            if (cells.empty()) continue;
            const CutDigest pd = digest_of(cells);
            const std::uint64_t p_tag = static_cast<std::uint64_t>(touched_pours[ti]);
            h1 = splitmix(h1 ^ pd.h1 ^ (p_tag * splitmix_first.value) ^ static_cast<std::uint64_t>(pd.count));
            h2 = splitmix(h2 + pd.h2 + (p_tag ^ splitmix_gamma.value) + static_cast<std::uint64_t>(pd.count));
            total_count += pd.count;
        }
        return {h1, h2, total_count};
    };
    fill_group_key(holes, parallel_group_key_scratch_);
    const auto found = parallel_group_verdicts_.find(parallel_group_key_scratch_);
    if (found != parallel_group_verdicts_.end()) return check_parallel_group(found->second);
    const int cache_net = (same_net && parallel_nets_.count(common_net) != 0) ? common_net : no_net;
    const Nm side = static_cast<Nm>(constants::verdict_block.value) * pours_[touched_pours.front()].picture.step;
    Item block = env;
    block.net = cache_net;
    block.shape.core[0] = {floor_of(c.x, side) * side + side / 2, floor_of(c.y, side) * side + side / 2};
    block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
    const ParallelSiteKey block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius,
                                    static_cast<std::int64_t>(env.first), static_cast<std::int64_t>(env.last), static_cast<std::int64_t>(cache_net)};
    const auto block_found = parallel_block_safe_.find(block_key);
    if (block_found != parallel_block_safe_.end()) {
        if (block_found->second) return check_parallel_group(true);
    } else {
        const bool safe = parallel_zero_reroute_safe(block);
        parallel_block_safe_.emplace(block_key, safe);
        if (safe) return check_parallel_group(true);
    }
    scratch_.group_pour_cells.resize(touched_pours.size());
    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
        fill_pierced_unblocked_group(pours_[touched_pours[ti]], holes, scratch_.group_pour_cells[ti]);
    }
    std::uint32_t total_count = 0;
    const CutDigest digest = combined_digest(scratch_.group_pour_cells, total_count);
    if (total_count == 0) return check_parallel_group(true);
    const auto digest_found = parallel_digest_cuts_.find(digest);
    if (digest_found != parallel_digest_cuts_.end()) return check_parallel_group(digest_found->second);
    std::size_t zero_ti = 0;
    bool kept = parallel_zero_reroute_with(touched_pours, touched_groups, [&](const Pour&) { return scratch_.group_pour_cells[zero_ti++]; });
    if (!kept) {
        bool any_same_net_hole = false;
        for (const Item& hole : holes) {
            if (!drilled_item(hole)) continue;
            for (const std::size_t pour_idx : touched_pours) {
                if (hole.net == pours_[pour_idx].net) {
                    any_same_net_hole = true;
                    break;
                }
            }
            if (any_same_net_hole) break;
        }
        bool single_rejected = false;
        if (!any_same_net_hole) {
            for (const Item& hole : holes) {
                if (!drilled_item(hole)) continue;
                bool touches_any = false;
                for (const std::size_t pour_idx : touched_pours) {
                    if (touches(pours_[pour_idx], hole)) {
                        touches_any = true;
                        break;
                    }
                }
                if (touches_any && !admits_single(hole)) {
                    single_rejected = true;
                    break;
                }
            }
        }
        if (!single_rejected) {
            std::vector<Box> curr_windows(touched_pours.size());
            for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
                curr_windows[ti] = far_window_of(pours_[touched_pours[ti]], scratch_.group_pour_cells[ti]);
            }
            const auto window_covers = [](const Box& outer, const Box& inner) -> bool {
                return outer.x0 <= inner.x0 && outer.y0 <= inner.y0 && outer.x1 >= inner.x1 && outer.y1 >= inner.y1;
            };
            const auto hits_reject_core = [&]() -> bool {
                for (std::size_t ci = parallel_reject_cores_.size(); ci-- > 0;) {
                    const ParallelRejectCore& entry = parallel_reject_cores_[ci];
                    if (entry.pours.size() > touched_pours.size()) continue;
                    std::size_t ti = 0;
                    bool matched = true;
                    for (std::size_t ei = 0; ei < entry.pours.size(); ++ei) {
                        while (ti < touched_pours.size() && touched_pours[ti] < entry.pours[ei]) ++ti;
                        if (ti == touched_pours.size() || touched_pours[ti] != entry.pours[ei]) {
                            matched = false;
                            break;
                        }
                        if (!window_covers(entry.windows[ei], curr_windows[ti])) {
                            matched = false;
                            break;
                        }
                        if (entry.cells[ei].size() > scratch_.group_pour_cells[ti].size() ||
                            !std::includes(scratch_.group_pour_cells[ti].begin(), scratch_.group_pour_cells[ti].end(),
                                           entry.cells[ei].begin(), entry.cells[ei].end())) {
                            matched = false;
                            break;
                        }
                    }
                    if (matched) return true;
                }
                return false;
            };
            const auto cache_eroded_or_exact = [&](const std::vector<std::vector<std::size_t>>& base_cells, const std::vector<Box>& base_used_windows) {
                std::vector<std::vector<std::size_t>> eroded_cells(touched_pours.size());
                bool any_eroded = false;
                for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
                    eroded_cells[ti] = erode_cells_8(pours_[touched_pours[ti]], base_cells[ti]);
                    if (!eroded_cells[ti].empty()) any_eroded = true;
                }
                if (any_eroded) {
                    std::vector<Box> pad_min_windows(pours_.size());
                    const Nm pad = static_cast<Nm>(constants::gang_reject_erode_pad.value);
                    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
                        const Pour& pour = pours_[touched_pours[ti]];
                        const Box& cw = curr_windows[ti];
                        pad_min_windows[touched_pours[ti]] = {
                            std::max<Nm>(0, cw.x0 - pad),
                            std::max<Nm>(0, cw.y0 - pad),
                            std::min(pour.picture.columns - 1, cw.x1 + pad),
                            std::min(pour.picture.rows - 1, cw.y1 + pad)
                        };
                    }
                    std::vector<Box> eroded_used_windows;
                    std::size_t eti = 0;
                    if (!keeps_parallel_with(touched_pours, touched_groups,
                                             [&](const Pour&) { return eroded_cells[eti++]; },
                                             nullptr, &pad_min_windows, &eroded_used_windows)) {
                        std::vector<Box> compact_wins;
                        compact_wins.reserve(touched_pours.size());
                        for (const std::size_t pour_idx : touched_pours) compact_wins.push_back(eroded_used_windows[pour_idx]);
                        record_parallel_reject_core(touched_pours, std::move(eroded_cells), std::move(compact_wins));
                        return;
                    }
                }
                std::vector<Box> compact_wins;
                compact_wins.reserve(touched_pours.size());
                for (const std::size_t pour_idx : touched_pours) compact_wins.push_back(base_used_windows[pour_idx]);
                record_parallel_reject_core(touched_pours, base_cells, std::move(compact_wins));
            };
            const auto cache_full_verdict = [&](bool verdict) {
                if (parallel_digest_cuts_.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value))
                    parallel_digest_cuts_.emplace(digest, verdict);
                parallel_group_verdicts_.emplace(parallel_group_key_scratch_, verdict);
            };
            if (hits_reject_core()) {
                cache_full_verdict(false);
                return check_parallel_group(false);
            }
            if (holes.size() >= static_cast<std::size_t>(constants::gang_subset_min.value)) {
                const std::size_t target = static_cast<std::size_t>(constants::gang_subset_target.value);
                std::size_t idx_min_x = holes.size(), idx_max_x = holes.size(), idx_min_y = holes.size(), idx_max_y = holes.size(), idx_ctr = holes.size();
                Nm min_bx = std::numeric_limits<Nm>::max(), max_bx = std::numeric_limits<Nm>::min();
                Nm min_by = std::numeric_limits<Nm>::max(), max_by = std::numeric_limits<Nm>::min();
                __int128 best_ctr_d2 = std::numeric_limits<__int128>::max();
                for (std::size_t i = 0; i < holes.size(); ++i) {
                    if (!drilled_item(holes[i])) continue;
                    const Box b = holes[i].shape.bound();
                    if (b.x0 < min_bx) {
                        min_bx = b.x0;
                        idx_min_x = i;
                    }
                    if (b.x1 > max_bx) {
                        max_bx = b.x1;
                        idx_max_x = i;
                    }
                    if (b.y0 < min_by) {
                        min_by = b.y0;
                        idx_min_y = i;
                    }
                    if (b.y1 > max_by) {
                        max_by = b.y1;
                        idx_max_y = i;
                    }
                    const Point hc = drill_center(holes[i]);
                    const __int128 dx = static_cast<__int128>(hc.x) - static_cast<__int128>(c.x);
                    const __int128 dy = static_cast<__int128>(hc.y) - static_cast<__int128>(c.y);
                    const __int128 d2 = dx * dx + dy * dy;
                    if (d2 < best_ctr_d2) {
                        best_ctr_d2 = d2;
                        idx_ctr = i;
                    }
                }
                std::vector<std::size_t> sub_indices;
                for (const std::size_t idx : {idx_min_x, idx_max_x, idx_min_y, idx_max_y, idx_ctr}) {
                    if (idx < holes.size() && sub_indices.size() < target &&
                        std::find(sub_indices.begin(), sub_indices.end(), idx) == sub_indices.end()) {
                        sub_indices.push_back(idx);
                    }
                }
                if (!sub_indices.empty() && sub_indices.size() < holes.size()) {
                    std::vector<Item> sub;
                    sub.reserve(sub_indices.size());
                    for (const std::size_t idx : sub_indices) sub.push_back(holes[idx]);
                    bool same_touched = true;
                    for (const std::size_t pour_idx : touched_pours) {
                        const Pour& pour = pours_[pour_idx];
                        bool hit = false;
                        for (const Item& sh : sub) {
                            if (touches(pour, sh)) {
                                hit = true;
                                break;
                            }
                        }
                        if (!hit) {
                            same_touched = false;
                            break;
                        }
                    }
                    if (same_touched) {
                        ParallelGroupKey sub_key;
                        fill_group_key(sub, sub_key);
                        std::vector<std::vector<std::size_t>> sub_cells(touched_pours.size());
                        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
                            fill_pierced_unblocked_group(pours_[touched_pours[ti]], sub, sub_cells[ti]);
                        }
                        std::vector<Box> sub_windows(touched_pours.size());
                        bool sub_windows_cover = true;
                        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
                            sub_windows[ti] = far_window_of(pours_[touched_pours[ti]], sub_cells[ti]);
                            if (!window_covers(sub_windows[ti], curr_windows[ti])) sub_windows_cover = false;
                        }
                        std::uint32_t sub_total_count = 0;
                        const CutDigest sub_digest = combined_digest(sub_cells, sub_total_count);
                        bool sub_resolved = false;
                        bool sub_kept = true;
                        if (sub_total_count == 0) {
                            sub_resolved = true;
                            sub_kept = true;
                        } else if (sub_windows_cover) {
                            const auto sub_v = parallel_group_verdicts_.find(sub_key);
                            if (sub_v != parallel_group_verdicts_.end()) {
                                sub_resolved = true;
                                sub_kept = sub_v->second;
                            } else {
                                const auto sub_d = parallel_digest_cuts_.find(sub_digest);
                                if (sub_d != parallel_digest_cuts_.end()) {
                                    sub_resolved = true;
                                    sub_kept = sub_d->second;
                                    parallel_group_verdicts_.emplace(sub_key, sub_kept);
                                }
                            }
                        }
                        std::vector<Box> sub_used_windows;
                        if (!sub_resolved) {
                            std::size_t sub_zero_ti = 0;
                            if (parallel_zero_reroute_with(touched_pours, touched_groups, [&](const Pour&) { return sub_cells[sub_zero_ti++]; })) {
                                sub_kept = true;
                                if (sub_windows_cover) {
                                    if (parallel_digest_cuts_.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value))
                                        parallel_digest_cuts_.emplace(sub_digest, true);
                                    parallel_group_verdicts_.emplace(sub_key, true);
                                }
                            } else {
                                std::vector<Box> min_wins_by_pour;
                                const std::vector<Box>* min_wins_ptr = nullptr;
                                if (!sub_windows_cover) {
                                    min_wins_by_pour.resize(pours_.size());
                                    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) min_wins_by_pour[touched_pours[ti]] = curr_windows[ti];
                                    min_wins_ptr = &min_wins_by_pour;
                                }
                                std::size_t sub_keep_ti = 0;
                                sub_kept = keeps_parallel_with(touched_pours, touched_groups, [&](const Pour&) { return sub_cells[sub_keep_ti++]; },
                                                               nullptr, min_wins_ptr, &sub_used_windows);
                                if (sub_windows_cover) {
                                    if (parallel_digest_cuts_.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value))
                                        parallel_digest_cuts_.emplace(sub_digest, sub_kept);
                                    parallel_group_verdicts_.emplace(sub_key, sub_kept);
                                }
                            }
                        }
                        if (!sub_kept) {
                            if (sub_used_windows.empty()) {
                                sub_used_windows.resize(pours_.size());
                                for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) sub_used_windows[touched_pours[ti]] = sub_windows[ti];
                            }
                            cache_eroded_or_exact(sub_cells, sub_used_windows);
                            cache_full_verdict(false);
                            return check_parallel_group(false);
                        }
                    }
                }
            }
            std::vector<Box> full_used_windows;
            std::size_t keep_ti = 0;
            kept = keeps_parallel_with(touched_pours, touched_groups, [&](const Pour&) { return scratch_.group_pour_cells[keep_ti++]; },
                                       nullptr, nullptr, &full_used_windows);
            if (!kept) cache_eroded_or_exact(scratch_.group_pour_cells, full_used_windows);
        }
    }
    if (parallel_digest_cuts_.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value))
        parallel_digest_cuts_.emplace(digest, kept);
    parallel_group_verdicts_.emplace(parallel_group_key_scratch_, kept);
    return check_parallel_group(kept);
}

Box PourGuard::far_window_of(const Pour& pour, const std::vector<std::size_t>& cells, Nm pad) {
    const Nm cols = pour.picture.columns;
    const Nm rows = pour.picture.rows;
    if (cells.empty() || cols <= 0 || rows <= 0) return {0, 0, std::max<Nm>(0, cols - 1), std::max<Nm>(0, rows - 1)};
    Nm lc = cols, lr = rows, hc = -1, hr = -1;
    for (const std::size_t at : cells) {
        const Nm r = static_cast<Nm>(at) / cols;
        const Nm c = static_cast<Nm>(at) - r * cols;
        lc = std::min(lc, c);
        hc = std::max(hc, c);
        lr = std::min(lr, r);
        hr = std::max(hr, r);
    }
    const Nm far_w = static_cast<Nm>(std::max(constants::reroute_reach.value, constants::reroute_far.value));
    const Nm reach = far_w * (std::max(hc - lc, hr - lr) + 1) + pad;
    return {std::max<Nm>(0, lc - reach), std::max<Nm>(0, lr - reach), std::min(cols - 1, hc + reach), std::min(rows - 1, hr + reach)};
}

std::vector<std::size_t> PourGuard::erode_cells_8(const Pour& pour, const std::vector<std::size_t>& cells) const {
    if (cells.empty()) return {};
    const Nm cols = pour.picture.columns;
    const Nm rows = pour.picture.rows;
    const std::size_t total = pour.picture.copper.size();
    Scratch& work = scratch_;
    if (work.holed.size() < total) {
        work.holed.assign(total, 0);
        work.hole_stamp = 0;
    }
    if (++work.hole_stamp == 0) {
        std::fill(work.holed.begin(), work.holed.end(), 0);
        work.hole_stamp = 1;
    }
    const std::uint32_t tag = work.hole_stamp;
    for (const std::size_t at : cells) work.holed[at] = tag;
    std::vector<std::size_t> out;
    out.reserve(cells.size());
    for (const std::size_t at : cells) {
        const Nm r = static_cast<Nm>(at) / cols;
        const Nm c = static_cast<Nm>(at) - r * cols;
        if (c == 0 || c + 1 >= cols || r == 0 || r + 1 >= rows) continue;
        bool interior = true;
        for (Nm dr = -1; dr <= 1 && interior; ++dr) {
            const std::size_t row_off = static_cast<std::size_t>((r + dr) * cols);
            for (Nm dc = -1; dc <= 1; ++dc) {
                if (work.holed[row_off + static_cast<std::size_t>(c + dc)] != tag) {
                    interior = false;
                    break;
                }
            }
        }
        if (interior) out.push_back(at);
    }
    return out;
}

void PourGuard::record_parallel_reject_core(std::vector<std::size_t> pours, std::vector<std::vector<std::size_t>> cells, std::vector<Box> windows) const {
    const std::size_t cap = static_cast<std::size_t>(constants::gang_reject_cache_cap.value);
    if (cap == 0) return;
    if (parallel_reject_cores_.size() >= cap) parallel_reject_cores_.erase(parallel_reject_cores_.begin());
    parallel_reject_cores_.push_back({std::move(pours), std::move(cells), std::move(windows)});
}

PourGuard::CutDigest PourGuard::digest_of(const std::vector<std::size_t>& cells) {
    std::uint64_t h1 = splitmix_gamma.value;
    std::uint64_t h2 = splitmix_second.value;
    for (const std::size_t at : cells) {
        const std::uint64_t v = static_cast<std::uint64_t>(at);
        h1 = splitmix(h1 ^ v);
        h2 = splitmix(h2 + (v ^ splitmix_first.value));
    }
    return {h1, h2, static_cast<std::uint32_t>(cells.size())};
}

void PourGuard::cache_digest_cut(Tile& tile, const Pour& pour, const CutDigest& digest, const std::vector<std::size_t>& cells, Point origin, Nm radius, bool kept) const {
    if (tile.digest_cuts.size() >= static_cast<std::size_t>(constants::tile_digest_cuts_cap.value)) return;
    Box centres{origin.x, origin.y, origin.x, origin.y};
    for (const std::size_t at : cells) {
        const Point centre = pour.picture.centre(at);
        centres = layout::united(centres, Box{centre.x, centre.y, centre.x, centre.y});
    }
    const bool was_empty = tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty();
    tile.centres = was_empty ? centres : layout::united(tile.centres, centres);
    tile.radius = was_empty ? radius : std::max(tile.radius, radius);
    tile.digest_cuts.emplace(digest, DigestCut{centres, kept});
}

bool PourGuard::admits_pour_single(Pour& pour, const Item& drilled) const {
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
        const CutDigest digest = digest_of(cells);
        const auto shared = tile.digest_cuts.find(digest);
        bool kept = false;
        const Box tile_box{key.x, key.y, key.x, key.y};
        if (shared != tile.digest_cuts.end()) {
            kept = checked(hole, shared->second.kept);
        } else {
            kept = keeps(pour, cells);
            cache_digest_cut(tile, pour, digest, cells, {key.x, key.y}, key.radius, kept);
        }
        const bool was_empty = tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty();
        tile.centres = was_empty ? tile_box : layout::united(tile.centres, tile_box);
        tile.radius = was_empty ? key.radius : std::max(tile.radius, key.radius);
        tile.verdicts.emplace(key, kept);
        return kept;
    };
    if (drilled.shape.count == 1) {
        const Site key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius};
        const Tile& tile = tile_of(pour, key);
        const auto found = tile.verdicts.find(key);
        if (found != tile.verdicts.end()) return checked(drilled, found->second);
        const Nm side = static_cast<Nm>(constants::verdict_block.value) * pour.picture.step;
        Item block = drilled;
        block.shape.core[0] = {pour.picture.origin.x + floor_of(key.x - pour.picture.origin.x, side) * side + side / 2,
                               pour.picture.origin.y + floor_of(key.y - pour.picture.origin.y, side) * side + side / 2};
        block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
        const Site block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius};
        Tile& block_tile = tile_of(pour, block_key);
        const auto block_found = block_tile.block_safe.find(block_key);
        bool safe = false;
        if (block_found != block_tile.block_safe.end()) {
            safe = block_found->second.safe;
        } else {
            std::vector<std::size_t> block_cells = pierced(pour.picture, block, pour.reach);
            block_cells.erase(std::remove_if(block_cells.begin(), block_cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), block_cells.end());
            bool local_only = false;
            safe = keeps_zero_reroute(pour, block_cells, &local_only);
            const bool was_empty = block_tile.verdicts.empty() && block_tile.block_safe.empty() && block_tile.digest_cuts.empty();
            block_tile.centres = was_empty ? Box{block_key.x, block_key.y, block_key.x, block_key.y}
                                           : layout::united(block_tile.centres, Box{block_key.x, block_key.y, block_key.x, block_key.y});
            block_tile.radius = was_empty ? block_key.radius : std::max(block_tile.radius, block_key.radius);
            block_tile.block_safe.emplace(block_key, BlockVerdict{safe, local_only});
        }
        if (safe) return checked(drilled, true);
    }
    return judged(drilled);
}

bool PourGuard::admits_single(const Item& drilled) const {
    if (!drilled_item(drilled)) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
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
        if (!admits_pour_single(pour, drilled)) return false;
    }
    if (touched_pours.empty()) return true;
    std::sort(touched_groups.begin(), touched_groups.end());
    touched_groups.erase(std::unique(touched_groups.begin(), touched_groups.end()), touched_groups.end());
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    if (drilled.shape.count == 1) {
        const int cache_net = parallel_nets_.count(drilled.net) != 0 ? drilled.net : no_net;
        const ParallelSiteKey site_key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius,
                                       static_cast<std::int64_t>(drilled.first), static_cast<std::int64_t>(drilled.last), static_cast<std::int64_t>(cache_net)};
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

std::vector<std::size_t> PourGuard::piercing_blockers(const Item& drilled, std::size_t soft_from, const std::vector<std::size_t>& firm) const {
    if (drilled.kind != ItemKind::via || !drilled_item(drilled)) return {};
    if (admits_single(drilled)) return {};
    std::vector<std::size_t> failing_pours, parallel_pours, parallel_groups;
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, drilled) || pour.net == drilled.net) continue;
        if (pour.parallel) {
            parallel_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) parallel_groups.push_back(*judge.group);
            continue;
        }
        if (!admits_pour_single(pour, drilled)) failing_pours.push_back(pour_idx);
    }
    std::uint32_t par_epoch = 0;
    if (!parallel_pours.empty()) {
        std::sort(parallel_groups.begin(), parallel_groups.end());
        parallel_groups.erase(std::unique(parallel_groups.begin(), parallel_groups.end()), parallel_groups.end());
        for (const std::size_t pour_idx : parallel_pours) refresh(pours_[pour_idx]);
        for (const std::size_t group_idx : parallel_groups)
            for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
        std::vector<std::size_t> parallel_failed;
        keeps_parallel_with(parallel_pours, parallel_groups, [&](const Pour& pour) { return pierced_unblocked(pour, drilled); }, &parallel_failed);
        par_epoch = scratch_.pour_cell_epoch;
        failing_pours.insert(failing_pours.end(), parallel_failed.begin(), parallel_failed.end());
    }
    if (failing_pours.empty()) return {};
    std::sort(failing_pours.begin(), failing_pours.end());
    failing_pours.erase(std::unique(failing_pours.begin(), failing_pours.end()), failing_pours.end());
    const Point origin = drill_center(drilled);
    struct Candidate {
        std::size_t cut_adj = 0;
        std::size_t flow_adj = 0;
        __int128 dist2 = 0;
        std::size_t id = 0;
    };
    std::vector<Candidate> candidates;
    std::unordered_map<std::size_t, std::size_t> candidate_index;
    for (const std::size_t pour_idx : failing_pours) {
        const Pour& pour = pours_[pour_idx];
        const IslandPicture& picture = pour.picture;
        const Nm cols = picture.columns, rows = picture.rows;
        const std::size_t total_cells = picture.copper.size();
        const std::vector<std::size_t> drilled_cells = pierced_unblocked(pour, drilled);
        std::vector<const Judge*> active_judges;
        std::vector<std::size_t> post_cut;
        const auto is_non_group_failing = [&](const Judge& judge) -> bool {
            if (judge.twin || judge.group.has_value()) return false;
            if (judge.flow < judge.need) return true;
            const std::size_t cross = count_crossing(pour, judge, drilled_cells);
            if (cross == 0 || judge.flow >= judge.need + cross) return false;
            const std::size_t wanted = cross - (judge.flow - judge.need);
            std::vector<std::size_t> judge_cut;
            if (reroute_progressive(pour, judge, drilled_cells, wanted, nullptr, nullptr, &judge_cut) < wanted) {
                post_cut.insert(post_cut.end(), judge_cut.begin(), judge_cut.end());
                return true;
            }
            return false;
        };
        for (const Judge& judge : pour.judges) {
            if (judge.twin) continue;
            if (judge.group.has_value()) {
                if (pour.parallel && par_epoch != 0 && !group_keeps_parallel(groups_[*judge.group], par_epoch)) active_judges.push_back(&judge);
            } else if (is_non_group_failing(judge)) {
                active_judges.push_back(&judge);
            }
        }
        for (const Judge& mj : pour.merged_judges) {
            if (mj.twin) continue;
            if (mj.group.has_value()) {
                if (pour.parallel && par_epoch != 0 && !group_keeps_parallel(merged_groups_[*mj.group], par_epoch)) active_judges.push_back(&mj);
            } else if (is_non_group_failing(mj)) {
                active_judges.push_back(&mj);
            }
        }
        if (active_judges.empty()) {
            const auto collect_fallback = [&](const Judge& judge) {
                if (judge.twin) return;
                if (judge.maxed || judge.flow <= judge.need || count_crossing(pour, judge, drilled_cells) > 0) active_judges.push_back(&judge);
            };
            for (const Judge& judge : pour.judges) collect_fallback(judge);
            for (const Judge& mj : pour.merged_judges) collect_fallback(mj);
        }
        if (active_judges.empty()) {
            for (const Judge& judge : pour.judges)
                if (!judge.twin && judge.flow > 0) active_judges.push_back(&judge);
            for (const Judge& mj : pour.merged_judges)
                if (!mj.twin && mj.flow > 0) active_judges.push_back(&mj);
        }
        std::vector<std::uint8_t> cell_role(total_cells, 0);
        if (!post_cut.empty()) {
            std::sort(post_cut.begin(), post_cut.end());
            post_cut.erase(std::unique(post_cut.begin(), post_cut.end()), post_cut.end());
            for (const std::size_t at : post_cut) cell_role[at] |= 3u;
        } else {
            const std::ptrdiff_t cols_diff = static_cast<std::ptrdiff_t>(cols);
            const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols_diff, -1, -cols_diff};
            for (const Judge* jp : active_judges) {
                const Judge& j = *jp;
                for (std::size_t at = 0; at < total_cells; ++at)
                    if (j.used[at]) cell_role[at] |= 1u;
                for (const std::size_t at : j.neck) cell_role[at] |= 3u;
                if (j.s_reachable.size() == total_cells) {
                    for (std::size_t at = 0; at < total_cells; ++at) {
                        if (!picture.copper[at] || pour.blocked[at] > 0 || j.s_reachable[at] == 0) continue;
                        const std::uint8_t mask = pour.sides[at];
                        for (std::size_t s = 0; s < offsets.size(); ++s) {
                            if (((mask >> s) & 1u) == 0) continue;
                            const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[s]);
                            if (picture.copper[nb] && pour.blocked[nb] == 0 && j.s_reachable[nb] == 0) {
                                cell_role[at] |= 2u;
                                cell_role[nb] |= 2u;
                            }
                        }
                    }
                }
            }
        }
        std::vector<std::uint32_t> seen_cell(total_cells, 0);
        std::uint32_t epoch = 0;
        for (const Hole& h : pour.holes) {
            if (h.id < soft_from || h.id >= world_.size() || !world_.present(h.id)) continue;
            const Item& it = world_.item(h.id);
            if (it.kind != ItemKind::via || it.net == pour.net) continue;
            if (std::find(firm.begin(), firm.end(), h.id) != firm.end()) continue;
            if (++epoch == 0) {
                std::fill(seen_cell.begin(), seen_cell.end(), 0);
                epoch = 1;
            }
            std::size_t cut_adj = 0, flow_adj = 0;
            for (const std::size_t at : h.cells) {
                const Nm r = static_cast<Nm>(at) / cols;
                const Nm c = static_cast<Nm>(at) - r * cols;
                for (Nm dr = -1; dr <= 1; ++dr) {
                    const Nm nr = r + dr;
                    if (nr < 0 || nr >= rows) continue;
                    const std::size_t row_off = static_cast<std::size_t>(nr * cols);
                    for (Nm dc = -1; dc <= 1; ++dc) {
                        const Nm nc = c + dc;
                        if (nc < 0 || nc >= cols) continue;
                        const std::size_t nb = row_off + static_cast<std::size_t>(nc);
                        if (seen_cell[nb] == epoch) continue;
                        seen_cell[nb] = epoch;
                        const std::uint8_t role = cell_role[nb];
                        if ((role & 2u) != 0) ++cut_adj;
                        if (role != 0) ++flow_adj;
                    }
                }
            }
            const auto existing = candidate_index.find(h.id);
            if (existing != candidate_index.end()) {
                candidates[existing->second].cut_adj += cut_adj;
                candidates[existing->second].flow_adj += flow_adj;
            } else {
                const Point pos = drill_center(it);
                const __int128 dx = static_cast<__int128>(pos.x) - static_cast<__int128>(origin.x);
                const __int128 dy = static_cast<__int128>(pos.y) - static_cast<__int128>(origin.y);
                candidate_index.emplace(h.id, candidates.size());
                candidates.push_back({cut_adj, flow_adj, dx * dx + dy * dy, h.id});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        const bool a_cut = a.cut_adj > 0, b_cut = b.cut_adj > 0;
        if (a_cut != b_cut) return a_cut > b_cut;
        const bool a_flow = a.flow_adj > 0, b_flow = b.flow_adj > 0;
        if (a_flow != b_flow) return a_flow > b_flow;
        if (a.cut_adj != b.cut_adj) return a.cut_adj > b.cut_adj;
        if (a.flow_adj != b.flow_adj) return a.flow_adj > b.flow_adj;
        return std::tie(a.dist2, a.id) < std::tie(b.dist2, b.id);
    });
    if (!candidates.empty() && (candidates.front().cut_adj > 0 || candidates.front().flow_adj > 0)) {
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
            [](const Candidate& c) { return c.cut_adj == 0 && c.flow_adj == 0; }), candidates.end());
    }
    std::vector<Candidate> foreign_cands, same_cands;
    for (const Candidate& c : candidates) {
        if (world_.item(c.id).net == drilled.net)
            same_cands.push_back(c);
        else
            foreign_cands.push_back(c);
    }
    const std::size_t foreign_cap = static_cast<std::size_t>(constants::pour_pierce_blocker_cap.value);
    const std::size_t same_cap = static_cast<std::size_t>(constants::pour_pierce_same_cap.value);
    if (foreign_cands.size() > foreign_cap) foreign_cands.resize(foreign_cap);
    if (same_cands.size() > same_cap) same_cands.resize(same_cap);
    std::vector<std::size_t> out;
    out.reserve(foreign_cands.size() + same_cands.size());
    for (const Candidate& c : foreign_cands) out.push_back(c.id);
    for (const Candidate& c : same_cands) out.push_back(c.id);
    return out;
}

std::vector<SaturatedPourPin> PourGuard::saturated_pins(const Item& drilled) const {
    if (!drilled_item(drilled)) return {};
    discover();
    struct Candidate {
        std::ptrdiff_t flow_margin = 0;
        double amps = 0.0;
        SaturatedPourPin pin;
    };
    std::vector<Candidate> candidates;
    for (Pour& pour : pours_) {
        if (!touches(pour, drilled)) continue;
        refresh(pour);
        if (admits_pour_single(pour, drilled)) continue;
        const std::vector<std::size_t> drilled_cells = pierced_unblocked(pour, drilled);
        if (drilled_cells.empty()) continue;
        const IslandPicture& picture = pour.picture;
        const std::size_t total_cells = picture.copper.size();
        const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(picture.columns);
        const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
        for (const Judge& judge : pour.judges) {
            if (judge.twin || judge.group.has_value()) continue;
            if (judge.flow > judge.need || !judge.maxed) continue;
            std::vector<std::size_t> post_cut;
            if (judge.flow >= judge.need) {
                const std::size_t crossing = count_crossing(pour, judge, drilled_cells);
                if (crossing == 0 || judge.flow >= judge.need + crossing) continue;
                const std::size_t wanted = crossing - (judge.flow - judge.need);
                if (reroute_progressive(pour, judge, drilled_cells, wanted, nullptr, nullptr, &post_cut) >= wanted) continue;
            }
            std::sort(post_cut.begin(), post_cut.end());
            post_cut.erase(std::unique(post_cut.begin(), post_cut.end()), post_cut.end());
            const auto in_post_cut = [&](std::size_t at) {
                return std::binary_search(post_cut.begin(), post_cut.end(), at);
            };
            const bool has_s_reach = judge.s_reachable.size() == total_cells;
            const std::ptrdiff_t flow_margin = static_cast<std::ptrdiff_t>(judge.flow) - static_cast<std::ptrdiff_t>(judge.need);
            const auto check_side = [&](const std::vector<std::size_t>& side, bool is_from) {
                for (const std::size_t p : side) {
                    const Pin& pin = pour.pins[p];
                    if (pin.pads.empty()) continue;
                    bool bottleneck = side.size() == 1;
                    if (!bottleneck) {
                        for (const std::size_t c : pin.cells) {
                            if (c >= total_cells) continue;
                            if (in_post_cut(c)) {
                                bottleneck = true;
                                break;
                            }
                            const std::uint8_t mask = pour.sides[c];
                            for (std::size_t s = 0; s < offsets.size(); ++s) {
                                if (((mask >> s) & 1u) == 0) continue;
                                const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(c) + offsets[s]);
                                if (!picture.copper[nb] || pour.blocked[nb] > 0) continue;
                                const bool reach_cut = has_s_reach && (is_from ? (judge.s_reachable[nb] == 0) : (judge.s_reachable[nb] != 0));
                                if (reach_cut || in_post_cut(nb)) {
                                    bottleneck = true;
                                    break;
                                }
                            }
                            if (bottleneck) break;
                        }
                    }
                    if (!bottleneck) continue;
                    const double mag = std::abs(pin.amps);
                    candidates.push_back({flow_margin, mag, SaturatedPourPin{pour.net, pour.layer, mag, pin.pads}});
                }
            };
            check_side(judge.from, true);
            check_side(judge.to, false);
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.flow_margin != b.flow_margin) return a.flow_margin < b.flow_margin;
        if (a.amps != b.amps) return a.amps > b.amps;
        return std::tie(a.pin.net, a.pin.layer, a.pin.pads.front()) < std::tie(b.pin.net, b.pin.layer, b.pin.pads.front());
    });
    std::vector<SaturatedPourPin> out;
    std::set<std::pair<int, std::size_t>> seen;
    for (Candidate& cand : candidates) {
        if (!seen.emplace(cand.pin.net, cand.pin.pads.front()).second) continue;
        out.push_back(std::move(cand.pin));
    }
    return out;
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
        for (const Judge& mj : pour.merged_judges) {
            if (!mj.group.has_value()) continue;
            for (const ParallelLeg& leg : merged_groups_[*mj.group].legs)
                if (!settle(pours_[leg.pour])) return false;
        }
    }
    return true;
}

bool PourGuard::group_holds(const ParallelGroup& group) const {
    const double eps = constants::parallel_ratio_eps.value;
    double combined = 0.0;
    for (const ParallelLeg& leg : group.legs) {
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double r_cu = leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        combined += std::min(leg.via_cap, r_cu);
    }
    return combined + eps >= 1.0;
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
        for (const Judge& mj : pour.merged_judges) {
            if (mj.group.has_value()) continue;
            if (mj.flow < mj.need) return false;
        }
        if (pour.judges.empty() && pour.merged_judges.empty()) {
            const IslandPicture& picture = pour.picture;
            std::vector<const std::vector<std::size_t>*> groups;
            for (const Pin& pin : pour.pins)
                if (pin.amps != 0 && !pin.cells.empty()) groups.push_back(&pin.cells);
            for (const std::vector<std::size_t>& anchor : pour.anchors)
                if (!anchor.empty()) groups.push_back(&anchor);
            if (groups.size() >= 2) {
                const std::size_t missing = picture.copper.size();
                std::size_t start = missing;
                for (const std::size_t at : *groups.front())
                    if (picture.copper[at] && pour.blocked[at] == 0) {
                        start = at;
                        break;
                    }
                if (start == missing) return false;
                const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(picture.columns);
                const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
                std::vector<std::uint8_t> seen(picture.copper.size(), 0);
                std::vector<std::size_t> queue;
                queue.push_back(start);
                seen[start] = 1;
                for (std::size_t head = 0; head < queue.size(); ++head) {
                    const std::size_t cur = queue[head];
                    const std::uint8_t mask = pour.sides[cur];
                    for (std::size_t side = 0; side < offsets.size(); ++side) {
                        if (((mask >> side) & 1u) == 0) continue;
                        const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
                        if (!picture.copper[next] || pour.blocked[next] > 0 || seen[next]) continue;
                        seen[next] = 1;
                        queue.push_back(next);
                    }
                }
                for (const std::vector<std::size_t>* grp : groups) {
                    bool reached = false;
                    for (const std::size_t at : *grp)
                        if (seen[at]) {
                            reached = true;
                            break;
                        }
                    if (!reached) return false;
                }
            }
        }
    }
    for (const ParallelGroup& group : groups_) {
        if (group.net != net) continue;
        if (!group_holds(group)) return false;
    }
    for (const ParallelGroup& group : merged_groups_) {
        if (group.net != net) continue;
        if (!group_holds(group)) return false;
    }
    return true;
}

bool PourGuard::holds_added(const std::vector<Item>& added_vias) {
    if (added_vias.empty()) return true;
    bool any_drilled = false;
    for (const Item& v : added_vias)
        if (drilled_item(v)) {
            any_drilled = true;
            break;
        }
    if (!any_drilled) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    std::vector<std::uint8_t> foreign_hit(pours_.size(), 0);
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        const Pour& pour = pours_[pour_idx];
        bool f_hit = false, o_hit = false;
        for (const Item& v : added_vias) {
            if (!drilled_item(v)) continue;
            if (touches(pour, v)) f_hit = true;
            else if (v.net == pour.net && v.first <= pour.layer && pour.layer <= v.last &&
                     layout::overlaps(layout::grown(v.shape.bound(), pour.reach), pour.bound))
                o_hit = true;
        }
        if (!f_hit && !o_hit) continue;
        touched_pours.push_back(pour_idx);
        foreign_hit[pour_idx] = f_hit ? 1 : 0;
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) touched_groups.push_back(*judge.group);
    }
    if (touched_pours.empty() && touched_groups.empty()) return true;
    std::sort(touched_groups.begin(), touched_groups.end());
    touched_groups.erase(std::unique(touched_groups.begin(), touched_groups.end()), touched_groups.end());
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        for (const Judge& judge : pour.judges) {
            if (judge.group.has_value()) continue;
            if (judge.flow < judge.need) return false;
        }
        for (const Judge& mj : pour.merged_judges) {
            if (mj.group.has_value()) continue;
            if (mj.flow < mj.need) return false;
        }
        if (pour.judges.empty() && pour.merged_judges.empty() && !holds(pour.net)) return false;
    }
    for (const std::size_t group_idx : touched_groups)
        if (!group_holds(groups_[group_idx])) return false;
    std::vector<std::size_t> touched_merged_groups;
    for (const std::size_t pour_idx : touched_pours)
        for (const Judge& mj : pours_[pour_idx].merged_judges)
            if (mj.group.has_value()) touched_merged_groups.push_back(*mj.group);
    std::sort(touched_merged_groups.begin(), touched_merged_groups.end());
    touched_merged_groups.erase(std::unique(touched_merged_groups.begin(), touched_merged_groups.end()), touched_merged_groups.end());
    for (const std::size_t group_idx : touched_merged_groups)
        if (!group_holds(merged_groups_[group_idx])) return false;
    for (const std::size_t pour_idx : touched_pours) {
        if (foreign_hit[pour_idx] == 0) continue;
        const Pour& pour = pours_[pour_idx];
        fill_pierced_group(pour, added_vias, group_cells_scratch_);
        if (!group_cells_scratch_.empty() && !keeps_connectivity(pour, group_cells_scratch_, true)) return false;
    }
    return true;
}

bool PourGuard::keeps(const Pour& pour, const Item& drilled) const {
    return keeps(pour, pierced_unblocked(pour, drilled));
}

bool PourGuard::keeps_zero_reroute(const Pour& pour, const std::vector<std::size_t>& cells, bool* local_only) const {
    if (cells.empty()) {
        if (local_only != nullptr) *local_only = true;
        return true;
    }
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    bool all_zero_crossing = true;
    const auto check_judge = [&](const Judge& judge) -> bool {
        const std::size_t crossing = count_crossing(pour, judge, cells);
        if (crossing != 0) all_zero_crossing = false;
        if (judge.twin) return true;
        return crossing == 0 || judge.flow >= judge.need + crossing;
    };
    std::uint64_t low = touched & ~touch_overflow_bit;
    while (low != 0) {
        const std::size_t ji = static_cast<std::size_t>(__builtin_ctzll(low));
        low &= low - 1;
        if (!check_judge(pour.judges[ji])) {
            if (local_only != nullptr) *local_only = false;
            return false;
        }
    }
    if ((touched & touch_overflow_bit) != 0) {
        for (std::size_t ji = touch_mask_overflow; ji < pour.judges.size(); ++ji)
            if (!check_judge(pour.judges[ji])) {
                if (local_only != nullptr) *local_only = false;
                return false;
            }
    }
    for (const Judge& mj : pour.merged_judges) {
        if (!check_judge(mj)) {
            if (local_only != nullptr) *local_only = false;
            return false;
        }
    }
    bool conn_local = false;
    if (!keeps_connectivity(pour, cells, false, local_only != nullptr ? &conn_local : nullptr)) {
        if (local_only != nullptr) *local_only = false;
        return false;
    }
    if (local_only != nullptr) *local_only = all_zero_crossing && conn_local;
    return true;
}

bool PourGuard::keeps(const Pour& pour, const std::vector<std::size_t>& cells) const {
    if (cells.empty()) return true;
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    std::vector<std::pair<std::size_t, const Judge*>>& mending = scratch_.mending;
    mending.clear();
    const auto check_judge = [&](const Judge& judge) -> bool {
        if (judge.twin) return true;
        const std::size_t crossing = count_crossing(pour, judge, cells);
        if (crossing == 0 || judge.flow >= judge.need + crossing) return true;
        if (judge.flow < judge.need) return false;
        mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
        return true;
    };
    std::uint64_t low = touched & ~touch_overflow_bit;
    while (low != 0) {
        const std::size_t ji = static_cast<std::size_t>(__builtin_ctzll(low));
        low &= low - 1;
        if (!check_judge(pour.judges[ji])) return false;
    }
    if ((touched & touch_overflow_bit) != 0) {
        for (std::size_t ji = touch_mask_overflow; ji < pour.judges.size(); ++ji)
            if (!check_judge(pour.judges[ji])) return false;
    }
    for (const Judge& mj : pour.merged_judges)
        if (!check_judge(mj)) return false;
    if (!keeps_connectivity(pour, cells)) return false;
    if (mending.empty()) return true;
    std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
    for (const auto& [wanted, judge] : mending)
        if (reroute_progressive(pour, *judge, cells, wanted) < wanted) return false;
    return true;
}

bool PourGuard::keeps_connectivity(const Pour& pour, const std::vector<std::size_t>& cells, bool already_blocked, bool* local_only) const {
    if (local_only != nullptr) *local_only = false;
    if (cells.empty()) {
        if (local_only != nullptr) *local_only = true;
        return true;
    }
    const IslandPicture& picture = pour.picture;
    const std::size_t total_cells = picture.copper.size();
    const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(picture.columns);
    const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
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
    bool hits_pin = false;
    for (const std::size_t at : cells) {
        work.holed[at] = cut_tag;
        if (pour.pin_role[at] != 0) hits_pin = true;
    }
    const auto has_open_outside_cut = [&](const std::vector<std::size_t>& target) -> bool {
        if (already_blocked) {
            bool touched = false;
            for (const std::size_t at : target) {
                if (!picture.copper[at]) continue;
                if (work.holed[at] == cut_tag) touched = true;
                if (pour.blocked[at] == 0) return true;
            }
            return !touched;
        }
        bool had_open = false, stays_open = false;
        for (const std::size_t at : target) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            had_open = true;
            if (work.holed[at] != cut_tag) {
                stays_open = true;
                break;
            }
        }
        return !had_open || stays_open;
    };
    if (hits_pin) {
        for (const Pin& pin : pour.pins) {
            if (pin.amps == 0 || pin.cells.empty()) continue;
            if (!has_open_outside_cut(pin.cells)) return false;
        }
        for (const Judge& mj : pour.merged_judges) {
            if (mj.merged_cells.empty()) continue;
            if (!has_open_outside_cut(mj.merged_cells)) return false;
        }
        for (const std::vector<std::size_t>& anchor : pour.anchors) {
            if (anchor.empty()) continue;
            if (!has_open_outside_cut(anchor)) return false;
        }
    }
    const std::uint32_t rim_tag = reserve_stamps(1);
    work.starts.clear();
    for (const std::size_t at : cells) {
        const std::uint8_t mask = pour.sides[at];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (picture.copper[next] && pour.blocked[next] == 0 && work.holed[next] != cut_tag && work.holed[next] != rim_tag) {
                work.holed[next] = rim_tag;
                work.starts.push_back(static_cast<std::uint32_t>(next));
            }
        }
    }
    if (work.starts.size() < 2) {
        if (local_only != nullptr) *local_only = !hits_pin;
        return true;
    }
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
            const std::uint8_t mask = pour.sides[cur];
            for (std::size_t side = 0; side < offsets.size(); ++side) {
                if (((mask >> side) & 1u) == 0) continue;
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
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
    if (clusters < 2) {
        if (local_only != nullptr) *local_only = !hits_pin;
        return true;
    }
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
            const std::uint8_t mask = pour.sides[cur];
            for (std::size_t side = 0; side < offsets.size(); ++side) {
                if (((mask >> side) & 1u) == 0) continue;
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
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
    const auto cells_in_surviving = [&](const std::vector<std::size_t>& target) {
        for (const std::size_t at : target) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            const std::uint32_t tag = work.holed[at];
            if (tag == cut_cur) continue;
            if (tag < base_tag || !work.comp_exhausted[find_root(tag - base_tag)]) return true;
        }
        return false;
    };
    const auto cells_in_comp = [&](const std::vector<std::size_t>& target, std::uint32_t comp) {
        for (const std::size_t at : target) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            const std::uint32_t tag = work.holed[at];
            if (tag >= base_tag && find_root(tag - base_tag) == comp) return true;
        }
        return false;
    };
    bool surviving_holds_all = (alive == 1);
    if (surviving_holds_all) {
        for (const Pin& pin : pour.pins) {
            if (pin.amps == 0 || pin.cells.empty()) continue;
            if (!cells_in_surviving(pin.cells)) {
                surviving_holds_all = false;
                break;
            }
        }
        if (surviving_holds_all) {
            for (const Judge& mj : pour.merged_judges) {
                if (mj.merged_cells.empty()) continue;
                if (!cells_in_surviving(mj.merged_cells)) {
                    surviving_holds_all = false;
                    break;
                }
            }
        }
        if (surviving_holds_all) {
            for (const std::vector<std::size_t>& anchor : pour.anchors) {
                if (anchor.empty()) continue;
                if (!cells_in_surviving(anchor)) {
                    surviving_holds_all = false;
                    break;
                }
            }
        }
        if (surviving_holds_all) return true;
    }
    for (std::uint32_t c = 0; c < clusters; ++c) {
        if (find_root(c) != c || !work.comp_exhausted[c] || work.comp_role[c] == 0) continue;
        bool holds_all = true;
        for (const Pin& pin : pour.pins) {
            if (pin.amps == 0 || pin.cells.empty()) continue;
            if (!cells_in_comp(pin.cells, c)) {
                holds_all = false;
                break;
            }
        }
        if (holds_all) {
            for (const Judge& mj : pour.merged_judges) {
                if (mj.merged_cells.empty()) continue;
                if (!cells_in_comp(mj.merged_cells, c)) {
                    holds_all = false;
                    break;
                }
            }
        }
        if (holds_all) {
            for (const std::vector<std::size_t>& anchor : pour.anchors) {
                if (anchor.empty()) continue;
                if (!cells_in_comp(anchor, c)) {
                    holds_all = false;
                    break;
                }
            }
        }
        if (holds_all) return true;
    }
    return false;
}

bool PourGuard::group_zero_reroute(const ParallelGroup& group, std::uint32_t cell_epoch) const {
    Scratch& work = scratch_;
    const double eps = constants::parallel_ratio_eps.value;
    double r_min = 0.0;
    std::size_t total_crossing = 0;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        std::size_t leg_cross = 0;
        if (work.pour_cell_stamp[leg.pour] == cell_epoch &&
            (leg.merged || (work.pour_touch_mask[leg.pour] & touch_bit(leg.judge)) != 0)) {
            const std::size_t cross = count_crossing(pour, judge, work.pour_cells[leg.pour]);
            leg_cross = std::min(cross, judge.flow);
            total_crossing += leg_cross;
        }
        const std::size_t base_flow = judge.flow - leg_cross;
        r_min += std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
    }
    return total_crossing == 0 || r_min + eps >= 1.0;
}

bool PourGuard::group_keeps_parallel(const ParallelGroup& group, std::uint32_t cell_epoch, const std::vector<Box>* min_windows, std::vector<Box>* used_windows) const {
    Scratch& work = scratch_;
    const double eps = constants::parallel_ratio_eps.value;
    std::vector<std::size_t>& crossing = work.group_crossing;
    std::vector<std::size_t>& candidates = work.group_candidates;
    crossing.assign(group.legs.size(), 0);
    candidates.clear();
    double r_min = 0.0, total_headroom = 0.0;
    std::size_t total_crossing = 0;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        if (work.pour_cell_stamp[leg.pour] == cell_epoch &&
            (leg.merged || (work.pour_touch_mask[leg.pour] & touch_bit(leg.judge)) != 0)) {
            const std::size_t cross = count_crossing(pour, judge, work.pour_cells[leg.pour]);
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
    if (total_crossing == 0 || r_min + eps >= 1.0) return true;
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
        const Judge& judge = leg_judge(leg);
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
        const Box* min_w = min_windows != nullptr ? &(*min_windows)[leg.pour] : nullptr;
        Box actual_w{};
        const std::size_t best_mended = reroute_progressive(pour, judge, cells, max_wanted, min_w, used_windows != nullptr ? &actual_w : nullptr);
        if (used_windows != nullptr) (*used_windows)[leg.pour] = actual_w;
        const double r_leg_post = std::min(leg.via_cap, static_cast<double>(base_flow + best_mended) * unit);
        r_post += std::max(0.0, r_leg_post - r_leg_min);
    }
    return r_post + eps >= 1.0;
}

template <typename CellsFn>
bool PourGuard::parallel_zero_reroute_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour) const {
    Scratch& work = scratch_;
    if (work.pour_cells.size() < pours_.size()) {
        work.pour_cells.resize(pours_.size());
        work.pour_touch_mask.assign(pours_.size(), 0);
        work.pour_cell_stamp.assign(pours_.size(), 0);
        work.pour_cell_epoch = 0;
    }
    if (++work.pour_cell_epoch == 0) {
        std::fill(work.pour_cell_stamp.begin(), work.pour_cell_stamp.end(), 0);
        work.pour_cell_epoch = 1;
    }
    const std::uint32_t cell_epoch = work.pour_cell_epoch;
    bool any_cells = false;
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = cells_for_pour(pour);
        if (cells.empty()) continue;
        std::uint64_t touched = 0;
        for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
        const auto check_non_group = [&](const Judge& judge) -> bool {
            if (judge.group.has_value() || judge.twin) return true;
            const std::size_t crossing = count_crossing(pour, judge, cells);
            return crossing == 0 || judge.flow >= judge.need + crossing;
        };
        std::uint64_t low = touched & ~touch_overflow_bit;
        while (low != 0) {
            const std::size_t ji = static_cast<std::size_t>(__builtin_ctzll(low));
            low &= low - 1;
            if (!check_non_group(pour.judges[ji])) return false;
        }
        if ((touched & touch_overflow_bit) != 0) {
            for (std::size_t ji = touch_mask_overflow; ji < pour.judges.size(); ++ji)
                if (!check_non_group(pour.judges[ji])) return false;
        }
        for (const Judge& mj : pour.merged_judges)
            if (!check_non_group(mj)) return false;
        if (!keeps_connectivity(pour, cells)) return false;
        work.pour_cells[pour_idx] = std::move(cells);
        work.pour_touch_mask[pour_idx] = touched;
        work.pour_cell_stamp[pour_idx] = cell_epoch;
        any_cells = true;
    }
    if (!any_cells) return true;
    for (const std::size_t group_idx : touched_groups)
        if (!group_zero_reroute(groups_[group_idx], cell_epoch)) return false;
    std::vector<std::size_t> touched_merged_groups;
    for (const std::size_t pour_idx : touched_pours)
        for (const Judge& mj : pours_[pour_idx].merged_judges)
            if (mj.group.has_value()) touched_merged_groups.push_back(*mj.group);
    std::sort(touched_merged_groups.begin(), touched_merged_groups.end());
    touched_merged_groups.erase(std::unique(touched_merged_groups.begin(), touched_merged_groups.end()), touched_merged_groups.end());
    for (const std::size_t group_idx : touched_merged_groups)
        if (!group_zero_reroute(merged_groups_[group_idx], cell_epoch)) return false;
    return true;
}

bool PourGuard::parallel_zero_reroute_safe(const Item& block) const {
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
    return parallel_zero_reroute_with(block_pours, block_groups, [&](const Pour& pour) { return pierced_unblocked(pour, block); });
}

template <typename CellsFn>
bool PourGuard::keeps_parallel_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour, std::vector<std::size_t>* failed_pours, const std::vector<Box>* min_windows, std::vector<Box>* used_windows) const {
    for (const std::size_t pour_idx : touched_pours) refresh(pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : groups_[group_idx].legs) refresh(pours_[leg.pour]);
    if (used_windows != nullptr) {
        used_windows->resize(pours_.size());
        for (const std::size_t pour_idx : touched_pours) {
            const IslandPicture& pic = pours_[pour_idx].picture;
            (*used_windows)[pour_idx] = {0, 0, std::max<Nm>(0, pic.columns - 1), std::max<Nm>(0, pic.rows - 1)};
        }
    }
    Scratch& work = scratch_;
    if (work.pour_cells.size() < pours_.size()) {
        work.pour_cells.resize(pours_.size());
        work.pour_touch_mask.assign(pours_.size(), 0);
        work.pour_cell_stamp.assign(pours_.size(), 0);
        work.pour_cell_epoch = 0;
    }
    if (++work.pour_cell_epoch == 0) {
        std::fill(work.pour_cell_stamp.begin(), work.pour_cell_stamp.end(), 0);
        work.pour_cell_epoch = 1;
    }
    const std::uint32_t cell_epoch = work.pour_cell_epoch;
    bool any_cells = false;
    std::vector<std::pair<std::size_t, const Judge*>>& mending = work.mending;
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = cells_for_pour(pour);
        if (cells.empty()) continue;
        std::uint64_t touched = 0;
        for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
        mending.clear();
        const auto check_non_group = [&](const Judge& judge) -> bool {
            if (judge.group.has_value() || judge.twin) return true;
            const std::size_t crossing = count_crossing(pour, judge, cells);
            if (crossing == 0 || judge.flow >= judge.need + crossing) return true;
            if (judge.flow < judge.need) return false;
            mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
            return true;
        };
        bool pour_ok = true;
        std::uint64_t low = touched & ~touch_overflow_bit;
        while (low != 0) {
            const std::size_t ji = static_cast<std::size_t>(__builtin_ctzll(low));
            low &= low - 1;
            if (!check_non_group(pour.judges[ji])) {
                pour_ok = false;
                break;
            }
        }
        if (pour_ok && (touched & touch_overflow_bit) != 0) {
            for (std::size_t ji = touch_mask_overflow; ji < pour.judges.size(); ++ji)
                if (!check_non_group(pour.judges[ji])) {
                    pour_ok = false;
                    break;
                }
        }
        if (pour_ok) {
            for (const Judge& mj : pour.merged_judges)
                if (!check_non_group(mj)) {
                    pour_ok = false;
                    break;
                }
        }
        if (pour_ok && !keeps_connectivity(pour, cells)) pour_ok = false;
        if (pour_ok && !mending.empty()) {
            std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
            const Box* min_w = min_windows != nullptr ? &(*min_windows)[pour_idx] : nullptr;
            Box actual_w{};
            for (const auto& [wanted, judge] : mending) {
                const std::size_t got = reroute_progressive(pour, *judge, cells, wanted, min_w, used_windows != nullptr ? &actual_w : nullptr);
                if (used_windows != nullptr) (*used_windows)[pour_idx] = actual_w;
                if (got < wanted) {
                    pour_ok = false;
                    break;
                }
            }
        }
        if (!pour_ok) {
            if (failed_pours == nullptr) return false;
            failed_pours->push_back(pour_idx);
        }
        work.pour_cells[pour_idx] = std::move(cells);
        work.pour_touch_mask[pour_idx] = touched;
        work.pour_cell_stamp[pour_idx] = cell_epoch;
        any_cells = true;
    }
    if (!any_cells) return true;
    for (const std::size_t group_idx : touched_groups) {
        if (!group_keeps_parallel(groups_[group_idx], cell_epoch, min_windows, used_windows)) {
            if (failed_pours == nullptr) return false;
            for (const ParallelLeg& leg : groups_[group_idx].legs) failed_pours->push_back(leg.pour);
        }
    }
    std::vector<std::size_t> touched_merged_groups;
    for (const std::size_t pour_idx : touched_pours)
        for (const Judge& mj : pours_[pour_idx].merged_judges)
            if (mj.group.has_value()) touched_merged_groups.push_back(*mj.group);
    std::sort(touched_merged_groups.begin(), touched_merged_groups.end());
    touched_merged_groups.erase(std::unique(touched_merged_groups.begin(), touched_merged_groups.end()), touched_merged_groups.end());
    for (const std::size_t group_idx : touched_merged_groups) {
        if (failed_pours != nullptr)
            for (const ParallelLeg& leg : merged_groups_[group_idx].legs) refresh(pours_[leg.pour]);
        if (!group_keeps_parallel(merged_groups_[group_idx], cell_epoch, min_windows, used_windows)) {
            if (failed_pours == nullptr) return false;
            for (const ParallelLeg& leg : merged_groups_[group_idx].legs) failed_pours->push_back(leg.pour);
        }
    }
    return failed_pours == nullptr || failed_pours->empty();
}

bool PourGuard::keeps_parallel(const Item& drilled, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups) const {
    return keeps_parallel_with(touched_pours, touched_groups, [&](const Pour& pour) { return pierced_unblocked(pour, drilled); });
}

void PourGuard::cuts(const Pour& pour, const Judge& judge, std::size_t at, std::vector<std::pair<std::int32_t, std::size_t>>& paths) const {
    if (judge.used[at]) {
        paths.emplace_back(judge.path[at], at);
        return;
    }
    const bool source = judge.source_of[at] != none, sink = judge.sink_of[at] != none;
    if (!source && !sink) return;
    const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(pour.picture.columns);
    const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
    const std::uint8_t mask = pour.sides[at];
    for (std::size_t side = 0; side < offsets.size(); ++side) {
        if (((mask >> side) & 1u) == 0) continue;
        const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
        if (!judge.used[next]) continue;
        if ((source && judge.feeder[next] == static_cast<std::int32_t>(at)) || (sink && judge.outlet[next] == static_cast<std::int32_t>(at))) paths.emplace_back(judge.path[next], next);
    }
}

std::size_t PourGuard::count_crossing(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells) const {
    Scratch& work = scratch_;
    const std::size_t needed = judge.flow + 1;
    if (work.path_seen.size() < needed) {
        work.path_seen.assign(needed, 0);
        work.path_seen_epoch = 0;
    }
    if (++work.path_seen_epoch == 0) {
        std::fill(work.path_seen.begin(), work.path_seen.end(), 0);
        work.path_seen_epoch = 1;
    }
    const std::uint32_t tag = work.path_seen_epoch;
    const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(pour.picture.columns);
    const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
    std::size_t crossing = 0;
    const auto mark_path = [&](std::int32_t pid) {
        if (pid < 0) return;
        const std::size_t p = static_cast<std::size_t>(pid);
        if (p >= work.path_seen.size()) work.path_seen.resize(p + 1, 0);
        if (work.path_seen[p] != tag) {
            work.path_seen[p] = tag;
            ++crossing;
        }
    };
    for (const std::size_t at : cells) {
        if (judge.used[at]) {
            mark_path(judge.path[at]);
            continue;
        }
        const bool source = judge.source_of[at] != none, sink = judge.sink_of[at] != none;
        if (!source && !sink) continue;
        const std::uint8_t mask = pour.sides[at];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (!judge.used[next]) continue;
            if ((source && judge.feeder[next] == static_cast<std::int32_t>(at)) || (sink && judge.outlet[next] == static_cast<std::int32_t>(at))) mark_path(judge.path[next]);
        }
    }
    for (const auto& [from, to] : judge.direct)
        if (std::binary_search(cells.begin(), cells.end(), from) || std::binary_search(cells.begin(), cells.end(), to)) ++crossing;
    return crossing;
}

std::size_t PourGuard::reroute_count(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, std::size_t widths, bool& whole) const {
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
    std::vector<std::pair<std::int32_t, std::size_t>>& crossing = work.crossing;
    crossing.clear();
    for (const std::size_t at : cells)
        cuts(pour, judge, at, crossing);
    std::sort(crossing.begin(), crossing.end());
    std::vector<std::size_t>&free_source = work.free_source, &free_sink = work.free_sink;
    std::vector<std::size_t>& chain = work.chain;
    std::vector<std::size_t>& cut_cells = work.cut_cells;
    std::vector<std::size_t>& lim_starts = work.lim_starts;
    std::vector<std::size_t>& lim_ends = work.lim_ends;
    if (work.ov.size() < total_cells) {
        work.ov.resize(total_cells);
        work.ov_stamp.assign(total_cells, 0);
        work.ov_epoch = 0;
    }
    if (work.marks.size() < 2 * total_cells) {
        work.marks.assign(2 * total_cells, Mark{});
        work.queue.assign(2 * total_cells, 0);
        work.stamp = 0;
    }
    const auto clipped_feeder = [&](std::size_t at) -> std::int32_t {
        const std::int32_t f = judge.feeder[at];
        return (f != none && in_window(static_cast<std::size_t>(f))) ? f : none;
    };
    std::vector<std::uint32_t>& starts = work.starts;
    std::vector<Mark>& marks = work.marks;
    std::vector<std::uint32_t>& queue = work.queue;
    std::uint32_t& stamp = work.stamp;
    const std::uint32_t unreached = static_cast<std::uint32_t>(2 * total_cells);
    const auto solve = [&](bool unwind_endpoints, bool& unwound_any) -> std::size_t {
        unwound_any = false;
        free_source.assign(judge.source_room.size(), 0);
        free_sink.assign(judge.sink_room.size(), 0);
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
            if (unwind_endpoints) {
                if (begin > 0 && from_source && judge.feeder[chain.front()] != none &&
                    in_window(static_cast<std::size_t>(judge.feeder[chain.front()]))) {
                    begin = 0;
                    unwound_any = true;
                }
                if (end < chain.size() && to_sink && judge.outlet[chain.back()] != none &&
                    in_window(static_cast<std::size_t>(judge.outlet[chain.back()]))) {
                    end = chain.size();
                    unwound_any = true;
                }
            }
            for (std::size_t index = begin; index < end; ++index)
                if (in_window(chain[index])) cut_cells.push_back(chain[index]);
            if (begin == 0) ++free_source[static_cast<std::size_t>(judge.source_of[static_cast<std::size_t>(judge.feeder[chain.front()])])];
            else lim_starts.push_back(chain[begin - 1]);
            if (end == chain.size()) ++free_sink[static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(judge.outlet[chain.back()])])];
            else lim_ends.push_back(chain[end]);
        }
        if (unwind_endpoints && !unwound_any) return 0;
        for (const auto& [from, to] : judge.direct)
            if (in_hole(from) || in_hole(to)) {
                ++free_source[static_cast<std::size_t>(judge.source_of[from])];
                ++free_sink[static_cast<std::size_t>(judge.sink_of[to])];
            }
        if (++work.ov_epoch == 0) {
            std::fill(work.ov_stamp.begin(), work.ov_stamp.end(), 0);
            work.ov_epoch = 1;
        }
        const std::uint32_t ov_epoch = work.ov_epoch;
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
        starts.clear();
        for (const std::size_t at : lim_starts) starts.push_back(static_cast<std::uint32_t>(at));
        const auto add_source_cells = [&](const std::vector<std::size_t>& src_cells, std::size_t slot) {
            if (free_source[slot] == 0) return;
            const std::int32_t slot_id = static_cast<std::int32_t>(slot);
            for (const std::size_t at : src_cells)
                if (judge.source_of[at] == slot_id && in_window(at) && picture.copper[at] && pour.blocked[at] == 0 && !in_hole(at))
                    starts.push_back(static_cast<std::uint32_t>(at));
        };
        if (judge.from.empty() && !judge.merged_cells.empty()) {
            add_source_cells(judge.merged_cells, 0);
        } else {
            for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
                add_source_cells(pour.pins[judge.from[slot]].cells, slot);
        }
        std::sort(starts.begin(), starts.end());
        starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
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
                    const bool from_lim_end = has_ov && work.ov[at].limited_end != 0;
                    if (from_used && judge.source_of[at] == none && !from_lim_start && !from_lim_end) visit(2 * at, here);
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
    };
    bool dummy = false;
    std::size_t mended = solve(false, dummy);
    if (mended < max_wanted) {
        bool unwound = false;
        const std::size_t u = solve(true, unwound);
        if (unwound) mended = std::max(mended, u);
    }
    return mended;
}

std::size_t PourGuard::reroute_progressive(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, const Box* min_window, Box* actual_window, std::vector<std::size_t>* post_cut_cells) const {
    if (post_cut_cells != nullptr) post_cut_cells->clear();
    if (actual_window != nullptr) {
        *actual_window = {0, 0, std::max<Nm>(0, pour.picture.columns - 1), std::max<Nm>(0, pour.picture.rows - 1)};
    }
    if (max_wanted == 0) return 0;
    const std::size_t reach_w = static_cast<std::size_t>(constants::reroute_reach.value);
    const std::size_t far_w = static_cast<std::size_t>(constants::reroute_far.value);
    const auto finish = [&](std::size_t result) -> std::size_t {
        if (verify_ && min_window == nullptr) {
            std::size_t ref = 0;
            bool ref_whole = false;
            for (std::size_t w = 1; w <= reach_w && ref < max_wanted && !ref_whole; ++w)
                ref = std::max(ref, reroute_count(pour, judge, cells, max_wanted, w, ref_whole));
            if (ref < max_wanted && !ref_whole && far_w > reach_w)
                ref = std::max(ref, reroute_count(pour, judge, cells, max_wanted, far_w, ref_whole));
            if (ref != result)
                throw RouteError("route: progressive reroute count " + std::to_string(result) + " differs from reference " + std::to_string(ref));
        }
        return result;
    };
    const IslandPicture& picture = pour.picture;
    const Nm columns = picture.columns, rows = picture.rows;
    const std::ptrdiff_t cols_diff = static_cast<std::ptrdiff_t>(columns);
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
    Nm hole_lc = columns, hole_lr = rows, hole_hc = -1, hole_hr = -1;
    for (const std::size_t at : cells) {
        work.holed[at] = hole_tag;
        const Nm row = static_cast<Nm>(at) / columns;
        const Nm col = static_cast<Nm>(at) - row * columns;
        hole_lc = std::min(hole_lc, col);
        hole_hc = std::max(hole_hc, col);
        hole_lr = std::min(hole_lr, row);
        hole_hr = std::max(hole_hr, row);
    }
    const auto in_hole = [&](std::size_t at) { return work.holed[at] == hole_tag; };
    std::vector<std::size_t> width_steps;
    for (std::size_t w = 1; w <= reach_w; ++w) width_steps.push_back(w);
    if (far_w > reach_w) width_steps.push_back(far_w);
    if (width_steps.empty()) return finish(0);
    const Nm hole_span = std::max(hole_hc - hole_lc, hole_hr - hole_lr) + 1;
    const Nm max_reach = static_cast<Nm>(width_steps.back()) * hole_span;
    Nm max_lc = std::max<Nm>(0, hole_lc - max_reach), max_lr = std::max<Nm>(0, hole_lr - max_reach);
    Nm max_hc = std::min(columns - 1, hole_hc + max_reach), max_hr = std::min(rows - 1, hole_hr + max_reach);
    if (min_window != nullptr) {
        max_lc = std::min(max_lc, std::max<Nm>(0, min_window->x0));
        max_lr = std::min(max_lr, std::max<Nm>(0, min_window->y0));
        max_hc = std::max(max_hc, std::min(columns - 1, min_window->x1));
        max_hr = std::max(max_hr, std::min(rows - 1, min_window->y1));
    }
    if (actual_window != nullptr) *actual_window = {max_lc, max_lr, max_hc, max_hr};
    const std::size_t max_count = static_cast<std::size_t>((max_hc - max_lc + 1 + 2) * (max_hr - max_lr + 1 + 2));
    const auto in_max = [&](std::size_t at) -> bool {
        const Nm row = static_cast<Nm>(at) / columns;
        const Nm col = static_cast<Nm>(at) - row * columns;
        return col >= max_lc && col <= max_hc && row >= max_lr && row <= max_hr;
    };
    std::vector<std::size_t>&free_source = work.free_source, &free_sink = work.free_sink;
    std::vector<std::pair<std::int32_t, std::size_t>>& crossing = work.crossing;
    crossing.clear();
    for (const std::size_t at : cells) cuts(pour, judge, at, crossing);
    std::sort(crossing.begin(), crossing.end());
    std::vector<std::size_t>& chain = work.chain;
    std::vector<std::size_t>& chain_back = work.chain_back;
    std::vector<std::size_t>& cut_cells = work.cut_cells;
    std::vector<std::size_t>& lim_starts = work.lim_starts;
    std::vector<std::size_t>& lim_ends = work.lim_ends;
    std::vector<std::uint8_t>& loc_state = work.loc_state;
    std::vector<std::uint8_t>& loc_state_tmp = work.loc_state_tmp;
    std::vector<std::int32_t>& loc_sink_slot = work.loc_sink_slot;
    std::vector<std::int32_t>& loc_sink_slot_tmp = work.loc_sink_slot_tmp;
    std::vector<std::pair<std::uint32_t, std::int32_t>>& loc_starts = work.loc_starts;
    std::vector<std::uint32_t>& loc_level = work.loc_level;
    std::vector<std::uint32_t>& loc_level_stamp = work.loc_level_stamp;
    std::vector<std::uint32_t>& loc_queue = work.loc_queue;
    std::vector<std::uint32_t>& loc_dfs_path = work.loc_dfs_path;
    std::vector<std::uint8_t>& loc_arc = work.loc_arc;
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    const auto step_coord = [&](Nm c, Nm r, std::size_t cur, std::size_t nxt, Nm& nc, Nm& nr) {
        const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(nxt) - static_cast<std::ptrdiff_t>(cur);
        nc = c;
        nr = r;
        if (d == 1) ++nc;
        else if (d == -1) --nc;
        else if (d == cols_diff) ++nr;
        else --nr;
    };
    const auto solve = [&](bool unwind_endpoints, bool& unwound_any, std::vector<std::size_t>* cut_out) -> std::size_t {
        unwound_any = false;
        if (cut_out != nullptr) cut_out->clear();
        free_source.assign(judge.source_room.size(), 0);
        free_sink.assign(judge.sink_room.size(), 0);
        cut_cells.clear();
        lim_starts.clear();
        lim_ends.clear();
        Nm req_lc = columns, req_lr = rows, req_hc = -1, req_hr = -1;
        const auto note_req = [&](std::size_t at) {
            const Nm r = static_cast<Nm>(at) / columns;
            const Nm c = static_cast<Nm>(at) - r * columns;
            req_lc = std::min(req_lc, c);
            req_hc = std::max(req_hc, c);
            req_lr = std::min(req_lr, r);
            req_hr = std::max(req_hr, r);
        };
        for (std::size_t group = 0; group < crossing.size();) {
            std::size_t following = group;
            while (following < crossing.size() && crossing[following].first == crossing[group].first) ++following;
            const std::size_t inside = crossing[group].second, holed = following - group;
            group = following;
            const Nm in_r = static_cast<Nm>(inside) / columns;
            const Nm in_c = static_cast<Nm>(inside) - in_r * columns;
            Nm back_c = in_c, back_r = in_r, fwd_c = in_c, fwd_r = in_r;
            chain_back.assign(1, inside);
            chain.clear();
            const bool inside_hit = in_hole(inside);
            std::size_t found = inside_hit ? 1 : 0;
            bool has_back_hit = inside_hit, has_fwd_hit = inside_hit;
            std::size_t first_back_hit = 0, last_fwd_hit = 0;
            bool source_holed = false, sink_holed = false;
            bool reached_source = false, reached_sink = false;
            bool back_alive = true, fwd_alive = true;
            {
                const std::int32_t f0 = judge.feeder[inside];
                if (f0 == none) {
                    back_alive = false;
                } else if (!judge.used[static_cast<std::size_t>(f0)]) {
                    reached_source = true;
                    back_alive = false;
                    if (in_hole(static_cast<std::size_t>(f0))) {
                        source_holed = true;
                        ++found;
                    }
                }
                const std::int32_t a0 = judge.after[inside];
                if (a0 == none) {
                    reached_sink = true;
                    fwd_alive = false;
                    if (judge.outlet[inside] != none && in_hole(static_cast<std::size_t>(judge.outlet[inside]))) {
                        sink_holed = true;
                        ++found;
                    }
                }
            }
            const auto step_back = [&]() {
                const std::size_t cur = chain_back.back();
                const std::size_t f = static_cast<std::size_t>(judge.feeder[cur]);
                Nm nc = 0, nr = 0;
                step_coord(back_c, back_r, cur, f, nc, nr);
                if (nc < max_lc || nc > max_hc || nr < max_lr || nr > max_hr) {
                    back_alive = false;
                    return;
                }
                back_c = nc;
                back_r = nr;
                chain_back.push_back(f);
                if (in_hole(f)) {
                    ++found;
                    has_back_hit = true;
                    first_back_hit = chain_back.size() - 1;
                }
                const std::int32_t nf = judge.feeder[f];
                if (nf == none) {
                    back_alive = false;
                } else if (!judge.used[static_cast<std::size_t>(nf)]) {
                    reached_source = true;
                    back_alive = false;
                    if (in_hole(static_cast<std::size_t>(nf))) {
                        source_holed = true;
                        ++found;
                    }
                }
            };
            const auto step_fwd = [&]() {
                const std::size_t cur = chain.empty() ? inside : chain.back();
                const std::size_t a = static_cast<std::size_t>(judge.after[cur]);
                Nm nc = 0, nr = 0;
                step_coord(fwd_c, fwd_r, cur, a, nc, nr);
                if (nc < max_lc || nc > max_hc || nr < max_lr || nr > max_hr) {
                    fwd_alive = false;
                    return;
                }
                fwd_c = nc;
                fwd_r = nr;
                chain.push_back(a);
                if (in_hole(a)) {
                    ++found;
                    has_fwd_hit = true;
                    last_fwd_hit = chain.size();
                }
                const std::int32_t na = judge.after[a];
                if (na == none) {
                    reached_sink = true;
                    fwd_alive = false;
                    if (judge.outlet[a] != none && in_hole(static_cast<std::size_t>(judge.outlet[a]))) {
                        sink_holed = true;
                        ++found;
                    }
                }
            };
            while (found < holed && (back_alive || fwd_alive)) {
                if (chain_back.size() + chain.size() > max_count)
                    throw RouteError("route: the pour guard's current paths on " + world_.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world_.board().rules.layers[pour.layer].name + " run round in a loop");
                if (back_alive) step_back();
                if (found < holed && fwd_alive) step_fwd();
            }
            if (found < holed) return 0;
            if (unwind_endpoints) {
                while (back_alive) {
                    if (chain_back.size() + chain.size() > max_count)
                        throw RouteError("route: the pour guard's current paths on " + world_.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world_.board().rules.layers[pour.layer].name + " run round in a loop");
                    step_back();
                }
                while (fwd_alive) {
                    if (chain_back.size() + chain.size() > max_count)
                        throw RouteError("route: the pour guard's current paths on " + world_.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world_.board().rules.layers[pour.layer].name + " run round in a loop");
                    step_fwd();
                }
            }
            if (!source_holed && !reached_source && has_back_hit && first_back_hit + 1 == chain_back.size() && back_alive) step_back();
            if (!sink_holed && !reached_sink && has_fwd_hit && last_fwd_hit == chain.size() && fwd_alive) step_fwd();
            if (chain_back.size() + chain.size() > max_count)
                throw RouteError("route: the pour guard's current paths on " + world_.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world_.board().rules.layers[pour.layer].name + " run round in a loop");
            std::reverse(chain_back.begin(), chain_back.end());
            chain_back.insert(chain_back.end(), chain.begin(), chain.end());
            const std::vector<std::size_t>& full_chain = chain_back;
            std::size_t begin = full_chain.size(), end = 0, used_found = 0;
            for (std::size_t index = 0; index < full_chain.size(); ++index)
                if (in_hole(full_chain[index])) {
                    begin = std::min(begin, index);
                    end = index + 1;
                    ++used_found;
                }
            if (source_holed) begin = 0;
            if (used_found == 0) end = begin;
            if (sink_holed) end = full_chain.size();
            if ((begin == 0 && !reached_source) || (end == full_chain.size() && !reached_sink)) return 0;
            if (unwind_endpoints) {
                if (begin > 0 && reached_source && judge.feeder[full_chain.front()] != none &&
                    in_max(static_cast<std::size_t>(judge.feeder[full_chain.front()]))) {
                    begin = 0;
                    unwound_any = true;
                    note_req(static_cast<std::size_t>(judge.feeder[full_chain.front()]));
                }
                if (end < full_chain.size() && reached_sink && judge.outlet[full_chain.back()] != none &&
                    in_max(static_cast<std::size_t>(judge.outlet[full_chain.back()]))) {
                    end = full_chain.size();
                    unwound_any = true;
                    note_req(static_cast<std::size_t>(judge.outlet[full_chain.back()]));
                }
            }
            for (std::size_t index = begin; index < end; ++index) {
                cut_cells.push_back(full_chain[index]);
                note_req(full_chain[index]);
            }
            if (begin == 0) {
                ++free_source[static_cast<std::size_t>(judge.source_of[static_cast<std::size_t>(judge.feeder[full_chain.front()])])];
            } else {
                lim_starts.push_back(full_chain[begin - 1]);
                note_req(full_chain[begin - 1]);
            }
            if (end == full_chain.size()) {
                ++free_sink[static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(judge.outlet[full_chain.back()])])];
            } else {
                lim_ends.push_back(full_chain[end]);
                note_req(full_chain[end]);
            }
        }
        if (unwind_endpoints && !unwound_any) return 0;
        for (const auto& [from, to] : judge.direct)
            if (in_hole(from) || in_hole(to)) {
                ++free_source[static_cast<std::size_t>(judge.source_of[from])];
                ++free_sink[static_cast<std::size_t>(judge.sink_of[to])];
            }
        bool has_free_source = false, has_free_sink = false;
        for (const std::size_t v : free_source)
            if (v > 0) {
                has_free_source = true;
                break;
            }
        for (const std::size_t v : free_sink)
            if (v > 0) {
                has_free_sink = true;
                break;
            }
        bool initialized = false;
        Nm prev_lc = 0, prev_lr = 0, prev_hc = -1, prev_hr = -1;
        std::size_t prev_span = 0, prev_wide = 0, prev_tall = 0;
        std::size_t mended = 0;
        for (std::size_t wi = unwind_endpoints ? (width_steps.size() - 1) : 0; wi < width_steps.size(); ++wi) {
            const std::size_t widths = width_steps[wi];
            const Nm reach = static_cast<Nm>(widths) * hole_span;
            Nm lc = std::max<Nm>(0, hole_lc - reach), lr = std::max<Nm>(0, hole_lr - reach);
            Nm hc = std::min(columns - 1, hole_hc + reach), hr = std::min(rows - 1, hole_hr + reach);
            if (wi + 1 == width_steps.size()) {
                lc = std::min(lc, max_lc);
                lr = std::min(lr, max_lr);
                hc = std::max(hc, max_hc);
                hr = std::max(hr, max_hr);
            }
            const bool whole = lc == 0 && lr == 0 && hc == columns - 1 && hr == rows - 1;
            if (req_lc <= req_hc && (lc > req_lc || hc < req_hc || lr > req_lr || hr < req_hr)) {
                if (whole) break;
                continue;
            }
            const std::size_t wide = static_cast<std::size_t>(hc - lc + 1);
            const std::size_t tall = static_cast<std::size_t>(hr - lr + 1);
            const std::size_t span = wide + 2;
            const std::size_t grid_cells = span * (tall + 2);
            const auto loc_of = [&](Nm gc, Nm gr) -> std::uint32_t {
                return static_cast<std::uint32_t>(static_cast<std::size_t>(gr - lr + 1) * span + static_cast<std::size_t>(gc - lc + 1));
            };
            const auto fill_cell = [&](std::vector<std::uint8_t>& dst_state, std::vector<std::int32_t>& dst_sink, Nm gc, Nm gr, std::uint32_t u) {
                const std::size_t g = static_cast<std::size_t>(gr * columns + gc);
                const bool base_open = picture.copper[g] && pour.blocked[g] == 0 && !in_hole(g);
                const bool is_src = judge.source_of[g] != none;
                const std::int32_t snk = judge.sink_of[g];
                const bool is_snk = snk != none;
                std::uint8_t st = dir_none;
                if (base_open && !is_src && (!is_snk || has_free_sink)) st = static_cast<std::uint8_t>(st | cell_open);
                if (base_open && is_snk && has_free_sink) {
                    st = static_cast<std::uint8_t>(st | cell_sink);
                    dst_sink[u] = snk;
                }
                if (judge.used[g]) {
                    st = static_cast<std::uint8_t>(st | cell_used);
                    const std::int32_t f = judge.feeder[g];
                    if (f != none) {
                        const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(f) - static_cast<std::ptrdiff_t>(g);
                        if (d == 1) {
                            if (gc + 1 <= hc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 0u);
                        } else if (d == cols_diff) {
                            if (gr + 1 <= hr) st = static_cast<std::uint8_t>((st & ~dir_mask) | 1u);
                        } else if (d == -1) {
                            if (gc - 1 >= lc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 2u);
                        } else if (d == -cols_diff) {
                            if (gr - 1 >= lr) st = static_cast<std::uint8_t>((st & ~dir_mask) | dir_n);
                        }
                    }
                }
                dst_state[u] = st;
            };
            if (!initialized) {
                loc_state.assign(grid_cells, 0);
                if (has_free_sink) loc_sink_slot.resize(grid_cells);
                for (Nm gr = lr; gr <= hr; ++gr) {
                    std::uint32_t u = loc_of(lc, gr);
                    for (Nm gc = lc; gc <= hc; ++gc, ++u) fill_cell(loc_state, loc_sink_slot, gc, gr, u);
                }
                for (const std::size_t g : cut_cells) {
                    const Nm gr = static_cast<Nm>(g) / columns;
                    const Nm gc = static_cast<Nm>(g) - gr * columns;
                    const std::uint32_t u = loc_of(gc, gr);
                    loc_state[u] = static_cast<std::uint8_t>((loc_state[u] & ~(cell_used | dir_mask)) | dir_none);
                }
                loc_starts.clear();
                for (const std::size_t g : lim_starts) {
                    const Nm gr = static_cast<Nm>(g) / columns;
                    const Nm gc = static_cast<Nm>(g) - gr * columns;
                    const std::uint32_t u = loc_of(gc, gr);
                    if ((loc_state[u] & cell_lim_start) == 0) {
                        loc_state[u] = static_cast<std::uint8_t>(loc_state[u] | cell_lim_start);
                        loc_starts.emplace_back(u, none);
                    }
                }
                for (const std::size_t g : lim_ends) {
                    const Nm gr = static_cast<Nm>(g) / columns;
                    const Nm gc = static_cast<Nm>(g) - gr * columns;
                    const std::uint32_t u = loc_of(gc, gr);
                    loc_state[u] = static_cast<std::uint8_t>((loc_state[u] & ~dir_mask) | dir_none | cell_lim_end);
                }
                if (has_free_source) {
                    const auto add_loc_sources = [&](const std::vector<std::size_t>& src_cells, std::size_t slot) {
                        if (free_source[slot] == 0) return;
                        const std::int32_t slot_id = static_cast<std::int32_t>(slot);
                        for (const std::size_t at : src_cells) {
                            if (judge.source_of[at] != slot_id || !picture.copper[at] || pour.blocked[at] != 0 || in_hole(at)) continue;
                            const Nm gr = static_cast<Nm>(at) / columns;
                            const Nm gc = static_cast<Nm>(at) - gr * columns;
                            if (gc >= lc && gc <= hc && gr >= lr && gr <= hr) loc_starts.emplace_back(loc_of(gc, gr), slot_id);
                        }
                    };
                    if (judge.from.empty() && !judge.merged_cells.empty()) {
                        add_loc_sources(judge.merged_cells, 0);
                    } else {
                        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
                            add_loc_sources(pour.pins[judge.from[slot]].cells, slot);
                    }
                }
                initialized = true;
            } else {
                if (lc == prev_lc && hc == prev_hc && lr == prev_lr && hr == prev_hr) {
                    if (whole) break;
                    continue;
                }
                loc_state_tmp.assign(grid_cells, 0);
                if (has_free_sink) loc_sink_slot_tmp.resize(grid_cells);
                for (Nm gr = lr; gr < prev_lr; ++gr) {
                    std::uint32_t u = loc_of(lc, gr);
                    for (Nm gc = lc; gc <= hc; ++gc, ++u) fill_cell(loc_state_tmp, loc_sink_slot_tmp, gc, gr, u);
                }
                for (Nm gr = prev_hr + 1; gr <= hr; ++gr) {
                    std::uint32_t u = loc_of(lc, gr);
                    for (Nm gc = lc; gc <= hc; ++gc, ++u) fill_cell(loc_state_tmp, loc_sink_slot_tmp, gc, gr, u);
                }
                for (Nm gr = prev_lr; gr <= prev_hr; ++gr) {
                    if (lc < prev_lc) {
                        std::uint32_t u = loc_of(lc, gr);
                        for (Nm gc = lc; gc < prev_lc; ++gc, ++u) fill_cell(loc_state_tmp, loc_sink_slot_tmp, gc, gr, u);
                    }
                    if (prev_hc < hc) {
                        std::uint32_t u = loc_of(prev_hc + 1, gr);
                        for (Nm gc = prev_hc + 1; gc <= hc; ++gc, ++u) fill_cell(loc_state_tmp, loc_sink_slot_tmp, gc, gr, u);
                    }
                }
                const std::size_t dx = static_cast<std::size_t>(prev_lc - lc);
                const std::size_t dy = static_cast<std::size_t>(prev_lr - lr);
                for (std::size_t y = 0; y < prev_tall; ++y) {
                    const std::size_t src_off = (y + 1) * prev_span + 1;
                    const std::size_t dst_off = (y + 1 + dy) * span + (1 + dx);
                    std::memcpy(&loc_state_tmp[dst_off], &loc_state[src_off], prev_wide);
                    if (has_free_sink) std::memcpy(&loc_sink_slot_tmp[dst_off], &loc_sink_slot[src_off], prev_wide * sizeof(std::int32_t));
                }
                loc_state.swap(loc_state_tmp);
                if (has_free_sink) loc_sink_slot.swap(loc_sink_slot_tmp);
                const auto restore_border = [&](Nm gc, Nm gr) {
                    const std::uint32_t u = loc_of(gc, gr);
                    std::uint8_t& st = loc_state[u];
                    if ((st & cell_used) == 0 || (st & dir_mask) != dir_none || (st & cell_lim_end) != 0) return;
                    const std::size_t g = static_cast<std::size_t>(gr * columns + gc);
                    const std::int32_t f = judge.feeder[g];
                    if (f == none) return;
                    const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(f) - static_cast<std::ptrdiff_t>(g);
                    if (d == 1 && gc == prev_hc && gc + 1 <= hc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 0u);
                    else if (d == cols_diff && gr == prev_hr && gr + 1 <= hr) st = static_cast<std::uint8_t>((st & ~dir_mask) | 1u);
                    else if (d == -1 && gc == prev_lc && gc - 1 >= lc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 2u);
                    else if (d == -cols_diff && gr == prev_lr && gr - 1 >= lr) st = static_cast<std::uint8_t>((st & ~dir_mask) | dir_n);
                };
                if (lr < prev_lr)
                    for (Nm gc = prev_lc; gc <= prev_hc; ++gc) restore_border(gc, prev_lr);
                if (hr > prev_hr)
                    for (Nm gc = prev_lc; gc <= prev_hc; ++gc) restore_border(gc, prev_hr);
                if (lc < prev_lc)
                    for (Nm gr = prev_lr; gr <= prev_hr; ++gr) restore_border(prev_lc, gr);
                if (hc > prev_hc)
                    for (Nm gr = prev_lr; gr <= prev_hr; ++gr) restore_border(prev_hc, gr);
                for (auto& [u, slot] : loc_starts) {
                    const std::size_t py = static_cast<std::size_t>(u) / prev_span;
                    const std::size_t px = static_cast<std::size_t>(u) - py * prev_span;
                    u = static_cast<std::uint32_t>((py + dy) * span + (px + dx));
                }
                if (has_free_source) {
                    const auto add_new_loc_sources = [&](const std::vector<std::size_t>& src_cells, std::size_t slot) {
                        if (free_source[slot] == 0) return;
                        const std::int32_t slot_id = static_cast<std::int32_t>(slot);
                        for (const std::size_t at : src_cells) {
                            if (judge.source_of[at] != slot_id || !picture.copper[at] || pour.blocked[at] != 0 || in_hole(at)) continue;
                            const Nm gr = static_cast<Nm>(at) / columns;
                            const Nm gc = static_cast<Nm>(at) - gr * columns;
                            if (gc >= lc && gc <= hc && gr >= lr && gr <= hr && !(gc >= prev_lc && gc <= prev_hc && gr >= prev_lr && gr <= prev_hr))
                                loc_starts.emplace_back(loc_of(gc, gr), slot_id);
                        }
                    };
                    if (judge.from.empty() && !judge.merged_cells.empty()) {
                        add_new_loc_sources(judge.merged_cells, 0);
                    } else {
                        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
                            add_new_loc_sources(pour.pins[judge.from[slot]].cells, slot);
                    }
                }
            }
            prev_lc = lc;
            prev_lr = lr;
            prev_hc = hc;
            prev_hr = hr;
            prev_span = span;
            prev_wide = wide;
            prev_tall = tall;
            const std::size_t loc_nodes = 2 * grid_cells;
            if (loc_level_stamp.size() < loc_nodes) {
                loc_level_stamp.assign(loc_nodes, 0);
                work.loc_epoch = 0;
            }
            if (loc_level.size() < loc_nodes) loc_level.resize(loc_nodes);
            if (loc_queue.size() < loc_nodes) loc_queue.resize(loc_nodes);
            if (loc_arc.size() < loc_nodes) loc_arc.resize(loc_nodes);
            const std::ptrdiff_t span_diff = static_cast<std::ptrdiff_t>(span);
            const std::array<std::ptrdiff_t, step_x.size()> loc_off{1, span_diff, -1, -span_diff};
            while (mended < max_wanted) {
                if (++work.loc_epoch == 0) {
                    std::fill(loc_level_stamp.begin(), loc_level_stamp.end(), 0);
                    work.loc_epoch = 1;
                }
                const std::uint32_t epoch = work.loc_epoch;
                std::uint32_t head = 0, tail = 0;
                for (const auto& [start_u, src_slot] : loc_starts) {
                    const bool active = src_slot < 0 ? ((loc_state[start_u] & cell_lim_start) != 0) : (free_source[static_cast<std::size_t>(src_slot)] > 0);
                    if (!active) continue;
                    const std::uint32_t root = (start_u << 1) | 1u;
                    if (loc_level_stamp[root] != epoch) {
                        loc_level_stamp[root] = epoch;
                        loc_level[root] = 0;
                        loc_arc[root] = 0;
                        loc_queue[tail++] = root;
                    }
                }
                if (tail == 0) break;
                std::uint32_t deepest = max_u32;
                while (head < tail) {
                    const std::uint32_t here = loc_queue[head++];
                    const std::uint32_t cur_lvl = loc_level[here];
                    if (cur_lvl >= deepest) break;
                    const std::uint32_t at = here >> 1;
                    const std::uint8_t st = loc_state[at];
                    const std::uint32_t nxt_lvl = cur_lvl + 1;
                    if ((here & 1u) != 0) {
                        for (std::uint8_t side = 0; side < dir_none; ++side) {
                            const std::uint32_t next = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[side]);
                            const std::uint8_t nst = loc_state[next];
                            if ((nst & cell_open) == 0 || (nst & dir_mask) == (side ^ 2u)) continue;
                            const bool is_sink = (nst & cell_sink) != 0;
                            if (is_sink && free_sink[static_cast<std::size_t>(loc_sink_slot[next])] == 0) continue;
                            const std::uint32_t nxt = next << 1;
                            if (loc_level_stamp[nxt] != epoch) {
                                loc_level_stamp[nxt] = epoch;
                                loc_level[nxt] = nxt_lvl;
                                loc_arc[nxt] = 0;
                                if (is_sink || (nst & cell_lim_end) != 0) {
                                    if (deepest == max_u32) deepest = nxt_lvl;
                                } else if (nxt_lvl < deepest) {
                                    loc_queue[tail++] = nxt;
                                }
                            }
                        }
                        if ((st & cell_used) != 0 && (st & (cell_lim_start | cell_lim_end)) == 0) {
                            const std::uint32_t nxt = at << 1;
                            if (loc_level_stamp[nxt] != epoch) {
                                loc_level_stamp[nxt] = epoch;
                                loc_level[nxt] = nxt_lvl;
                                loc_arc[nxt] = 0;
                                if (nxt_lvl < deepest) loc_queue[tail++] = nxt;
                            }
                        }
                    } else {
                        if ((st & cell_used) == 0) {
                            const std::uint32_t nxt = here | 1u;
                            if (loc_level_stamp[nxt] != epoch) {
                                loc_level_stamp[nxt] = epoch;
                                loc_level[nxt] = nxt_lvl;
                                loc_arc[nxt] = 0;
                                if (nxt_lvl < deepest) loc_queue[tail++] = nxt;
                            }
                        }
                        const std::uint8_t fdir = st & dir_mask;
                        if (fdir != dir_none) {
                            const std::uint32_t f = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[fdir]);
                            const std::uint32_t nxt = (f << 1) | 1u;
                            if (loc_level_stamp[nxt] != epoch) {
                                loc_level_stamp[nxt] = epoch;
                                loc_level[nxt] = nxt_lvl;
                                loc_arc[nxt] = 0;
                                if (nxt_lvl < deepest) loc_queue[tail++] = nxt;
                            }
                        }
                    }
                }
                if (deepest == max_u32) {
                    if (cut_out != nullptr) {
                        cut_out->clear();
                        for (Nm gr = lr; gr <= hr; ++gr) {
                            std::uint32_t u = loc_of(lc, gr);
                            const std::size_t row_base = static_cast<std::size_t>(gr * columns);
                            for (Nm gc = lc; gc <= hc; ++gc, ++u) {
                                const std::size_t g = row_base + static_cast<std::size_t>(gc);
                                if (!picture.copper[g] || pour.blocked[g] > 0 || in_hole(g)) continue;
                                bool on_cut = (loc_state[u] & cell_used) != 0 &&
                                              loc_level_stamp[u << 1] == epoch &&
                                              loc_level_stamp[(u << 1) | 1u] != epoch;
                                if (!on_cut && loc_level_stamp[(u << 1) | 1u] == epoch) {
                                    const auto crosses_nb = [&](std::uint32_t nb, std::size_t g_nb) -> bool {
                                        return picture.copper[g_nb] && pour.blocked[g_nb] == 0 && !in_hole(g_nb) &&
                                               judge.source_of[g_nb] == none && loc_level_stamp[nb << 1] != epoch;
                                    };
                                    if ((gc + 1 <= hc && crosses_nb(u + 1, g + 1)) ||
                                        (gr + 1 <= hr && crosses_nb(u + static_cast<std::uint32_t>(span), g + static_cast<std::size_t>(columns))) ||
                                        (gc > lc && crosses_nb(u - 1, g - 1)) ||
                                        (gr > lr && crosses_nb(u - static_cast<std::uint32_t>(span), g - static_cast<std::size_t>(columns)))) {
                                        on_cut = true;
                                    }
                                }
                                if (on_cut) cut_out->push_back(g);
                            }
                        }
                    }
                    break;
                }
                for (const auto& [start_u, src_slot] : loc_starts) {
                    if (mended >= max_wanted) break;
                    const std::uint32_t root = (start_u << 1) | 1u;
                    if (loc_level_stamp[root] != epoch) continue;
                    while (mended < max_wanted && loc_arc[root] <= dir_none) {
                        const bool active = src_slot < 0 ? ((loc_state[start_u] & cell_lim_start) != 0) : (free_source[static_cast<std::size_t>(src_slot)] > 0);
                        if (!active) break;
                        loc_dfs_path.clear();
                        loc_dfs_path.push_back(root);
                        bool augmented = false;
                        while (!loc_dfs_path.empty()) {
                            const std::uint32_t cur = loc_dfs_path.back();
                            const std::uint32_t at = cur >> 1;
                            const std::uint8_t st = loc_state[at];
                            const std::uint32_t nxt_lvl = loc_level[cur] + 1;
                            bool pushed = false;
                            if ((cur & 1u) != 0) {
                                while (loc_arc[cur] < dir_none) {
                                    const std::uint8_t side = loc_arc[cur];
                                    const std::uint32_t next = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[side]);
                                    const std::uint8_t nst = loc_state[next];
                                    if ((nst & cell_open) != 0 && (nst & dir_mask) != (side ^ 2u)) {
                                        const bool is_sink = (nst & cell_sink) != 0;
                                        if (!is_sink || free_sink[static_cast<std::size_t>(loc_sink_slot[next])] > 0) {
                                            const std::uint32_t nxt = next << 1;
                                            if (loc_level_stamp[nxt] == epoch && loc_level[nxt] == nxt_lvl) {
                                                if (is_sink || (nst & cell_lim_end) != 0) {
                                                    loc_dfs_path.push_back(nxt);
                                                    for (std::size_t i = 1; i < loc_dfs_path.size(); ++i) {
                                                        const std::uint32_t before = loc_dfs_path[i - 1], step = loc_dfs_path[i];
                                                        const std::uint32_t sa = step >> 1, ba = before >> 1;
                                                        const bool s_odd = (step & 1u) != 0, b_odd = (before & 1u) != 0;
                                                        bool keep_arc = false;
                                                        if (!s_odd && b_odd && sa != ba) {
                                                            if ((loc_state[sa] & cell_sink) == 0) {
                                                                const std::uint8_t fd = dir_from_delta(static_cast<std::ptrdiff_t>(ba) - static_cast<std::ptrdiff_t>(sa), span_diff);
                                                                loc_state[sa] = static_cast<std::uint8_t>((loc_state[sa] & ~dir_mask) | fd);
                                                            } else {
                                                                keep_arc = true;
                                                            }
                                                        } else if (s_odd && !b_odd && sa == ba) {
                                                            loc_state[sa] = static_cast<std::uint8_t>(loc_state[sa] | cell_used);
                                                        } else if (!s_odd && b_odd && sa == ba) {
                                                            loc_state[sa] = static_cast<std::uint8_t>(loc_state[sa] & ~cell_used);
                                                        } else if (s_odd && !b_odd && sa != ba) {
                                                            const std::uint8_t fd = dir_from_delta(static_cast<std::ptrdiff_t>(sa) - static_cast<std::ptrdiff_t>(ba), span_diff);
                                                            if ((loc_state[ba] & dir_mask) == fd) loc_state[ba] = static_cast<std::uint8_t>((loc_state[ba] & ~dir_mask) | dir_none);
                                                        }
                                                        if (!keep_arc) ++loc_arc[before];
                                                    }
                                                    if (src_slot < 0) loc_state[start_u] = static_cast<std::uint8_t>(loc_state[start_u] & ~cell_lim_start);
                                                    else --free_source[static_cast<std::size_t>(src_slot)];
                                                    if ((loc_state[next] & cell_lim_end) != 0) loc_state[next] = static_cast<std::uint8_t>(loc_state[next] & ~cell_lim_end);
                                                    else --free_sink[static_cast<std::size_t>(loc_sink_slot[next])];
                                                    ++mended;
                                                    augmented = true;
                                                    break;
                                                }
                                                if (nxt_lvl < deepest) {
                                                    loc_dfs_path.push_back(nxt);
                                                    pushed = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    ++loc_arc[cur];
                                }
                                if (augmented) break;
                                if (!pushed && loc_arc[cur] == dir_none) {
                                    if ((st & cell_used) != 0 && (st & (cell_lim_start | cell_lim_end)) == 0) {
                                        const std::uint32_t nxt = at << 1;
                                        if (loc_level_stamp[nxt] == epoch && loc_level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                            loc_dfs_path.push_back(nxt);
                                            pushed = true;
                                        }
                                    }
                                    if (!pushed) ++loc_arc[cur];
                                }
                            } else {
                                if (loc_arc[cur] == 0) {
                                    if ((st & cell_used) == 0) {
                                        const std::uint32_t nxt = cur | 1u;
                                        if (loc_level_stamp[nxt] == epoch && loc_level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                            loc_dfs_path.push_back(nxt);
                                            pushed = true;
                                        }
                                    }
                                    if (!pushed) ++loc_arc[cur];
                                }
                                if (!pushed && loc_arc[cur] == 1) {
                                    const std::uint8_t fdir = st & dir_mask;
                                    if (fdir != dir_none) {
                                        const std::uint32_t f = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[fdir]);
                                        const std::uint32_t nxt = (f << 1) | 1u;
                                        if (loc_level_stamp[nxt] == epoch && loc_level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                            loc_dfs_path.push_back(nxt);
                                            pushed = true;
                                        }
                                    }
                                    if (!pushed) ++loc_arc[cur];
                                }
                            }
                            if (!pushed) {
                                loc_dfs_path.pop_back();
                                if (!loc_dfs_path.empty()) ++loc_arc[loc_dfs_path.back()];
                            }
                        }
                        if (!augmented) break;
                    }
                }
            }
            if (mended >= max_wanted || whole) break;
        }
        if (cut_out != nullptr && mended >= max_wanted) cut_out->clear();
        return mended;
    };
    bool dummy = false;
    std::size_t got = solve(false, dummy, post_cut_cells);
    if (got < max_wanted) {
        bool unwound = false;
        std::vector<std::size_t> unwound_cut;
        const std::size_t u = solve(true, unwound, post_cut_cells ? &unwound_cut : nullptr);
        if (unwound) {
            got = std::max(got, u);
            if (post_cut_cells != nullptr) {
                if (got >= max_wanted) post_cut_cells->clear();
                else if (!unwound_cut.empty()) *post_cut_cells = std::move(unwound_cut);
            }
        }
    }
    return finish(got);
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

void PourGuard::augment(const Pour& pour, Judge& judge, std::size_t goal) const {
    judge.s_reachable.clear();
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
    const std::size_t node_count = 2 * count;
    if (stamps_.size() < node_count) {
        stamps_.assign(node_count, 0);
        level_.assign(node_count, 0);
        line_.assign(node_count, 0);
        arc_.assign(node_count, 0);
        stamp_ = 0;
    }
    const auto node = [](std::size_t at, bool leaving) -> std::uint32_t { return static_cast<std::uint32_t>((at << 1) | (leaving ? 1u : 0u)); };
    const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(picture.columns);
    const std::array<std::ptrdiff_t, step_x.size()> offsets{1, cols, -1, -cols};
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    while (judge.flow < goal) {
        if (++stamp_ == 0) {
            std::fill(stamps_.begin(), stamps_.end(), 0);
            stamp_ = 1;
        }
        const std::uint32_t mark = stamp_;
        std::size_t head = 0, tail = 0;
        for (const std::size_t at : sources) {
            const std::size_t slot = static_cast<std::size_t>(judge.source_of[at]);
            if (judge.emitted[slot] >= judge.source_room[slot]) continue;
            const std::uint32_t root = node(at, true);
            stamps_[root] = mark;
            level_[root] = 0;
            arc_[root] = 0;
            line_[tail++] = root;
        }
        if (tail == 0) {
            judge.maxed = true;
            return;
        }
        std::uint32_t deepest = max_u32;
        while (head < tail) {
            const std::uint32_t here = line_[head++];
            const std::uint32_t cur_lvl = level_[here];
            if (cur_lvl >= deepest) break;
            const std::size_t at = static_cast<std::size_t>(here >> 1);
            const std::uint32_t nxt_lvl = cur_lvl + 1;
            if ((here & 1u) != 0) {
                const std::uint8_t mask = pour.sides[at];
                for (std::size_t side = 0; side < offsets.size(); ++side) {
                    if (((mask >> side) & 1u) == 0) continue;
                    const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
                    if (!open(next) || judge.source_of[next] != none || judge.feeder[next] == static_cast<std::int32_t>(at)) continue;
                    const std::int32_t slot = judge.sink_of[next];
                    if (slot != none && judge.absorbed[static_cast<std::size_t>(slot)] >= judge.sink_room[static_cast<std::size_t>(slot)]) continue;
                    const std::uint32_t nxt = node(next, false);
                    if (stamps_[nxt] != mark) {
                        stamps_[nxt] = mark;
                        level_[nxt] = nxt_lvl;
                        arc_[nxt] = 0;
                        if (slot != none) {
                            if (deepest == max_u32) deepest = nxt_lvl;
                        } else if (nxt_lvl < deepest) {
                            line_[tail++] = nxt;
                        }
                    }
                }
                if (judge.used[at] && judge.source_of[at] == none) {
                    const std::uint32_t nxt = node(at, false);
                    if (stamps_[nxt] != mark) {
                        stamps_[nxt] = mark;
                        level_[nxt] = nxt_lvl;
                        arc_[nxt] = 0;
                        if (nxt_lvl < deepest) line_[tail++] = nxt;
                    }
                }
            } else {
                if (!judge.used[at]) {
                    const std::uint32_t nxt = here | 1u;
                    if (stamps_[nxt] != mark) {
                        stamps_[nxt] = mark;
                        level_[nxt] = nxt_lvl;
                        arc_[nxt] = 0;
                        if (nxt_lvl < deepest) line_[tail++] = nxt;
                    }
                }
                if (judge.feeder[at] != none) {
                    const std::uint32_t nxt = node(static_cast<std::size_t>(judge.feeder[at]), true);
                    if (stamps_[nxt] != mark) {
                        stamps_[nxt] = mark;
                        level_[nxt] = nxt_lvl;
                        arc_[nxt] = 0;
                        if (nxt_lvl < deepest) line_[tail++] = nxt;
                    }
                }
            }
        }
        if (deepest == max_u32) {
            judge.maxed = true;
            judge.neck.clear();
            judge.s_reachable.assign(count, 0);
            for (std::size_t at = 0; at < count; ++at) {
                if (stamps_[node(at, false)] == mark || stamps_[node(at, true)] == mark) judge.s_reachable[at] = 1;
                if (judge.used[at] && stamps_[node(at, false)] == mark && stamps_[node(at, true)] != mark) judge.neck.push_back(at);
            }
            return;
        }
        for (const std::size_t src_at : sources) {
            if (judge.flow >= goal) break;
            const std::size_t src_slot = static_cast<std::size_t>(judge.source_of[src_at]);
            const std::uint32_t root = node(src_at, true);
            if (stamps_[root] != mark) continue;
            while (judge.flow < goal && judge.emitted[src_slot] < judge.source_room[src_slot] && arc_[root] <= dir_none) {
                dfs_path_.clear();
                dfs_path_.push_back(root);
                bool augmented = false;
                while (!dfs_path_.empty()) {
                    const std::uint32_t cur = dfs_path_.back();
                    const std::size_t at = static_cast<std::size_t>(cur >> 1);
                    const std::uint32_t nxt_lvl = level_[cur] + 1;
                    bool pushed = false;
                    if ((cur & 1u) != 0) {
                        const std::uint8_t mask = pour.sides[at];
                        while (arc_[cur] < dir_none) {
                            const std::uint8_t side = arc_[cur];
                            if (((mask >> side) & 1u) != 0) {
                                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
                                if (open(next) && judge.source_of[next] == none && judge.feeder[next] != static_cast<std::int32_t>(at)) {
                                    const std::int32_t slot = judge.sink_of[next];
                                    if (slot == none || judge.absorbed[static_cast<std::size_t>(slot)] < judge.sink_room[static_cast<std::size_t>(slot)]) {
                                        const std::uint32_t nxt = node(next, false);
                                        if (stamps_[nxt] == mark && level_[nxt] == nxt_lvl) {
                                            if (slot != none) {
                                                dfs_path_.push_back(nxt);
                                                for (std::size_t i = 1; i < dfs_path_.size(); ++i) {
                                                    const std::uint32_t before = dfs_path_[i - 1], step = dfs_path_[i];
                                                    const std::size_t sa = static_cast<std::size_t>(step >> 1), ba = static_cast<std::size_t>(before >> 1);
                                                    const bool s_odd = (step & 1u) != 0, b_odd = (before & 1u) != 0;
                                                    judge.wrote.push_back(sa);
                                                    judge.wrote.push_back(ba);
                                                    bool keep_arc = false;
                                                    if (!s_odd && b_odd && sa != ba) {
                                                        if (judge.sink_of[sa] == none) judge.feeder[sa] = static_cast<std::int32_t>(ba);
                                                        else keep_arc = true;
                                                    } else if (s_odd && !b_odd && sa == ba) {
                                                        judge.used[sa] = 1;
                                                    } else if (!s_odd && b_odd && sa == ba) {
                                                        judge.used[sa] = 0;
                                                    } else if (s_odd && !b_odd && sa != ba) {
                                                        if (judge.feeder[ba] == static_cast<std::int32_t>(sa)) judge.feeder[ba] = none;
                                                    }
                                                    if (!keep_arc) ++arc_[before];
                                                }
                                                const std::size_t end = next;
                                                const std::size_t last = static_cast<std::size_t>(dfs_path_[dfs_path_.size() - 2] >> 1);
                                                judge.wrote.push_back(last);
                                                judge.wrote.push_back(end);
                                                if (judge.source_of[last] != none) judge.direct.emplace_back(last, end);
                                                else judge.outlet[last] = static_cast<std::int32_t>(end);
                                                ++judge.emitted[src_slot];
                                                ++judge.absorbed[static_cast<std::size_t>(slot)];
                                                ++judge.flow;
                                                augmented = true;
                                                break;
                                            }
                                            if (nxt_lvl < deepest) {
                                                dfs_path_.push_back(nxt);
                                                pushed = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                            }
                            ++arc_[cur];
                        }
                        if (augmented) break;
                        if (!pushed && arc_[cur] == dir_none) {
                            if (judge.used[at] && judge.source_of[at] == none) {
                                const std::uint32_t nxt = node(at, false);
                                if (stamps_[nxt] == mark && level_[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                    dfs_path_.push_back(nxt);
                                    pushed = true;
                                }
                            }
                            if (!pushed) ++arc_[cur];
                        }
                    } else {
                        if (arc_[cur] == 0) {
                            if (!judge.used[at]) {
                                const std::uint32_t nxt = cur | 1u;
                                if (stamps_[nxt] == mark && level_[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                    dfs_path_.push_back(nxt);
                                    pushed = true;
                                }
                            }
                            if (!pushed) ++arc_[cur];
                        }
                        if (!pushed && arc_[cur] == 1) {
                            if (judge.feeder[at] != none) {
                                const std::uint32_t nxt = node(static_cast<std::size_t>(judge.feeder[at]), true);
                                if (stamps_[nxt] == mark && level_[nxt] == nxt_lvl && nxt_lvl < deepest) {
                                    dfs_path_.push_back(nxt);
                                    pushed = true;
                                }
                            }
                            if (!pushed) ++arc_[cur];
                        }
                    }
                    if (!pushed) {
                        dfs_path_.pop_back();
                        if (!dfs_path_.empty()) ++arc_[dfs_path_.back()];
                    }
                }
                if (!augmented) break;
            }
        }
    }
}

}
