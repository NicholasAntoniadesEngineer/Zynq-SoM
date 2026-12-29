#include "route_guard_internal.hpp"

#include <numeric>

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using CutKind = GuardDetail::CutKind;

struct IslandSide {
    const PourLoad* load = nullptr;
    std::vector<std::size_t> cells;
    bool has_direct = false;
};

struct MultiNetContext {
    std::set<int> multi_nets;
    std::map<int, std::vector<Box>> feed_boxes;
    std::map<int, std::vector<Box>> draw_boxes;
    std::map<int, std::vector<const Item*>> stitch_vias;
    std::set<std::pair<std::size_t, std::size_t>> stack_bridged_islands;
};

Nm compute_widest_probe(const Board& board, bool spare, Nm coarse) {
    Nm widest = 0;
    for (const ViaKind& kind : board.rules.vias) widest = std::max(widest, kind.pad);
    Nm widest_probe = widest;
    if (!spare) return widest_probe;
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
    return widest_probe;
}

std::size_t uf_find_root(std::vector<std::size_t>& uf, std::size_t x) {
    while (uf[x] != x) {
        uf[x] = uf[uf[x]];
        x = uf[x];
    }
    return x;
}

void union_net_drills(int net, const std::vector<std::size_t>& active_layers, const std::map<std::size_t, const Islands*>& island_refs,
                      const std::vector<const Item*>& drilled, const std::map<std::pair<std::size_t, std::size_t>, std::size_t>& node_of,
                      std::size_t node_count, std::vector<std::size_t>& uf) {
    for (const Item* item : drilled) {
        if (item->net != net) continue;
        std::size_t first_node = node_count;
        for (const std::size_t layer : active_layers) {
            if (item->first > layer || layer > item->last) continue;
            const Islands& on_isl = *island_refs.at(layer);
            for (const std::size_t u : on_isl.under(*item)) {
                const auto it = node_of.find({layer, u});
                if (it == node_of.end()) continue;
                if (first_node == node_count) first_node = it->second;
                else uf[uf_find_root(uf, first_node)] = uf_find_root(uf, it->second);
            }
        }
    }
}

void mark_bridged_for_net(const Board& board, int net, const std::vector<std::size_t>& active_layers, const std::map<std::size_t, const Islands*>& island_refs,
                          const std::vector<const Item*>& drilled, const std::vector<PourLoad>& loads, Nm coarse,
                          std::set<std::pair<std::size_t, std::size_t>>& bridged) {
    std::vector<std::pair<std::size_t, std::size_t>> nodes;
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> node_of;
    for (const std::size_t layer : active_layers) {
        const Islands& on_isl = *island_refs.at(layer);
        for (std::size_t u = 0; u < on_isl.count(); ++u) {
            if (on_isl.net(u) != net) continue;
            node_of[{layer, u}] = nodes.size();
            nodes.push_back({layer, u});
        }
    }
    if (nodes.empty()) return;
    std::vector<std::size_t> uf(nodes.size());
    std::iota(uf.begin(), uf.end(), std::size_t{0});
    union_net_drills(net, active_layers, island_refs, drilled, node_of, nodes.size(), uf);
    std::vector<char> comp_feed(nodes.size(), 0), comp_draw(nodes.size(), 0);
    const auto mark_item_on_layers = [&](const Item& item, double amps, bool check_span) {
        bool touched = false;
        for (const std::size_t layer : active_layers) {
            if (check_span && (item.first > layer || layer > item.last)) continue;
            const Islands& on_isl = *island_refs.at(layer);
            for (const std::size_t u : on_isl.under(item)) {
                const auto it = node_of.find({layer, u});
                if (it == node_of.end()) continue;
                const std::size_t r = uf_find_root(uf, it->second);
                if (amps > 0) comp_feed[r] = 1;
                else comp_draw[r] = 1;
                touched = true;
            }
        }
        return touched;
    };
    for (const PourLoad& load : loads) {
        if (load.net != net || load.amps == 0) continue;
        bool touched_any = false;
        for (const Item* item : load.drills) touched_any |= mark_item_on_layers(*item, load.amps, true);
        if (!touched_any && !load.pads.empty()) {
            const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via];
            const Nm landing = kind.pad + coarse;
            for (const Item* pad : load.pads) {
                Item probe = *pad;
                probe.net = net;
                probe.shape = rectangle(layout::grown(pad->shape.bound(), landing));
                mark_item_on_layers(probe, load.amps, false);
            }
        }
    }
    for (std::size_t idx = 0; idx < nodes.size(); ++idx) {
        const std::size_t r = uf_find_root(uf, idx);
        if (comp_feed[r] && comp_draw[r]) bridged.insert(nodes[idx]);
    }
}

MultiNetContext build_multi_net_context(const Board& board, const std::map<int, std::size_t>& net_layer_count, const std::vector<std::size_t>& active_layers,
                                        const std::map<std::size_t, const Islands*>& island_refs, const std::vector<const Item*>& drilled,
                                        const std::vector<PourLoad>& loads, Nm coarse) {
    MultiNetContext ctx;
    for (const auto& [net, count] : net_layer_count)
        if (count >= 2) ctx.multi_nets.insert(net);
    if (ctx.multi_nets.empty()) return ctx;
    for (const PourLoad& load : loads) {
        if (load.amps == 0 || load.pads.empty() || ctx.multi_nets.count(load.net) == 0) continue;
        std::vector<Box>& dst = load.amps > 0 ? ctx.feed_boxes[load.net] : ctx.draw_boxes[load.net];
        for (const Item* pad : load.pads) dst.push_back(pad->shape.bound());
    }
    for (const Item* item : drilled) {
        if (item->kind != ItemKind::via || ctx.multi_nets.count(item->net) == 0) continue;
        std::size_t hit_layers = 0;
        for (const std::size_t layer : active_layers) {
            if (item->first > layer || layer > item->last) continue;
            const Islands& on_isl = *island_refs.at(layer);
            const std::vector<std::size_t> under = on_isl.under(*item);
            if (std::any_of(under.begin(), under.end(), [&](std::size_t u) { return on_isl.net(u) == item->net; })) ++hit_layers;
        }
        if (hit_layers >= 2) ctx.stitch_vias[item->net].push_back(item);
    }
    for (const int net : ctx.multi_nets)
        mark_bridged_for_net(board, net, active_layers, island_refs, drilled, loads, coarse, ctx.stack_bridged_islands);
    return ctx;
}

void mark_load_fallback_on_layer(const Board& board, const Islands& islands, const PourLoad* load, const ViaKind& kind, Nm coarse,
                                 std::map<std::size_t, std::vector<std::size_t>>& marks) {
    const Nm landing = kind.pad + coarse;
    for (const Item* pad : load->pads) {
        Item probe = *pad;
        probe.net = load->net;
        probe.shape = rectangle(layout::grown(pad->shape.bound(), landing));
        for (const std::size_t island : islands.under(probe)) {
            const std::vector<std::size_t> found = GuardDetail::marked(islands.picture(island), pad->shape, landing);
            marks[island].insert(marks[island].end(), found.begin(), found.end());
        }
    }
    if (!marks.empty()) return;
    Box pins = load->pads.front()->shape.bound();
    for (const Item* pad : load->pads) pins = layout::united(pins, pad->shape.bound());
    std::optional<std::pair<std::size_t, Point>> nearest;
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t island = 0; island < islands.count(); ++island) {
        if (islands.net(island) != load->net) continue;
        const IslandPicture& picture = islands.picture(island);
        for (std::size_t at = 0; at < picture.copper.size(); ++at) {
            if (!picture.copper[at]) continue;
            const double away = GuardDetail::distance_to(picture.centre(at), pins);
            if (away >= best) continue;
            best = away;
            nearest = std::make_pair(island, picture.centre(at));
        }
    }
    if (nearest) {
        const Nm spread = static_cast<Nm>(vias_for(std::abs(load->amps), kind.drill)) * (kind.drill + board.rules.hole_spacing) + kind.pad / 2 + coarse;
        marks[nearest->first] = GuardDetail::marked(islands.picture(nearest->first), disc(nearest->second, 0), spread);
    }
}

void collect_load_sides_on_layer(const Board& board, std::size_t layer, const Islands& islands, const std::vector<const PourLoad*>& carried,
                                 const MultiNetContext& multi, Nm coarse, std::map<std::size_t, std::vector<IslandSide>>& feeding,
                                 std::map<std::size_t, std::vector<IslandSide>>& drawing) {
    for (const PourLoad* load : carried) {
        const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(load->net)].net_class].via];
        std::map<std::size_t, std::vector<std::size_t>> marks;
        std::set<std::size_t> direct_islands;
        for (const Item* item : load->drills)
            if (item->first <= layer && layer <= item->last)
                for (const std::size_t island : islands.under(*item)) {
                    const std::vector<std::size_t> found = GuardDetail::marked(islands.picture(island), item->shape, coarse);
                    marks[island].insert(marks[island].end(), found.begin(), found.end());
                    direct_islands.insert(island);
                }
        if (multi.multi_nets.count(load->net) != 0) {
            const auto sv = multi.stitch_vias.find(load->net);
            if (sv != multi.stitch_vias.end()) {
                std::vector<Box> my_boxes;
                for (const Item* pad : load->pads) my_boxes.push_back(pad->shape.bound());
                const auto opp_it = load->amps > 0 ? multi.draw_boxes.find(load->net) : multi.feed_boxes.find(load->net);
                const auto opp_end = load->amps > 0 ? multi.draw_boxes.end() : multi.feed_boxes.end();
                for (const Item* v : sv->second) {
                    if (v->first > layer || layer > v->last) continue;
                    if (opp_it != opp_end && !opp_it->second.empty() &&
                        GuardDetail::min_distance_to_boxes(v->shape.core[0], my_boxes) > GuardDetail::min_distance_to_boxes(v->shape.core[0], opp_it->second))
                        continue;
                    for (const std::size_t island : islands.under(*v)) {
                        if (islands.net(island) != load->net || direct_islands.count(island) != 0) continue;
                        const std::vector<std::size_t> found = GuardDetail::marked(islands.picture(island), v->shape, coarse);
                        marks[island].insert(marks[island].end(), found.begin(), found.end());
                    }
                }
            }
        }
        if (marks.empty()) mark_load_fallback_on_layer(board, islands, load, kind, coarse, marks);
        for (auto& [island, cells] : marks) {
            std::sort(cells.begin(), cells.end());
            cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
            if (!cells.empty()) (load->amps > 0 ? feeding : drawing)[island].push_back({load, std::move(cells), direct_islands.count(island) != 0});
        }
    }
}

void init_pour_pins_and_grid(const World& world, std::size_t layer, std::size_t island, const Islands& islands, const std::vector<IslandSide>& feeds,
                             const std::vector<IslandSide>& draws, Pour& pour) {
    const Board& board = world.board();
    for (const std::vector<IslandSide>* group : {&feeds, &draws}) {
        for (const IslandSide& side : *group) {
            Pin pin;
            pin.amps = side.load->amps;
            for (const Item* pad : side.load->pads) pin.pads.push_back(static_cast<std::size_t>(pad - &world.item(0)));
            const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(side.load->net)].net_class].via];
            double direct_amps = 0.0;
            bool direct_pad = false;
            for (const Item* item : side.load->drills) {
                if (item->first > layer || layer > item->last) continue;
                const std::vector<std::size_t> under = islands.under(*item);
                if (std::find(under.begin(), under.end(), island) == under.end()) continue;
                if (item->kind == ItemKind::pad) direct_pad = true;
                else direct_amps += drill_amps(*item, kind.drill);
            }
            pin.has_direct = side.has_direct;
            pin.settled = side.has_direct && (direct_pad || direct_amps >= std::abs(side.load->amps));
            pin.landed = pin.settled;
            pin.band = side.cells;
            pin.cells = side.cells;
            (group == &feeds ? pour.feed_pins : pour.draw_pins).push_back(pour.pins.size());
            pour.pins.push_back(std::move(pin));
        }
    }
    const IslandPicture& picture = pour.picture;
    pour.bound = {picture.origin.x, picture.origin.y, picture.origin.x + picture.columns * picture.step, picture.origin.y + picture.rows * picture.step};
    pour.blocked.assign(picture.copper.size(), 0);
    pour.sides.assign(picture.copper.size(), 0);
    GuardDetail::update_pin_roles(pour);
    for (Nm row = 0; row < picture.rows; ++row)
        for (Nm column = 0; column < picture.columns; ++column)
            for (std::size_t side = 0; side < step_x.size(); ++side) {
                const Nm next_column = column + step_x[side], next_row = row + step_y[side];
                if (next_column >= 0 && next_row >= 0 && next_column < picture.columns && next_row < picture.rows)
                    pour.sides[static_cast<std::size_t>(row * picture.columns + column)] |= static_cast<std::uint8_t>(1u << side);
            }
}

void append_pour_judge(const PourGuard& guard, Pour& pour, const std::vector<std::size_t>& from, const std::vector<std::size_t>& to,
                       double amps, CutKind kind, std::size_t pin_pad, Nm coarse) {
    const Nm full = width_for(amps, pour.copper, pour.inner);
    const Nm needs = pour.share_ratio < 1.0 ? static_cast<Nm>(std::ceil(static_cast<double>(full) * pour.share_ratio)) : full;
    if (needs <= pour.least) return;
    Judge one;
    one.full_need = full;
    one.amps = amps;
    one.kind = kind;
    one.pin_pad = pin_pad;
    one.need = cells_for(needs, coarse);
    one.cap = one.need + pour.slack;
    one.from = from;
    one.to = to;
    one.used.assign(pour.picture.copper.size(), 0);
    one.feeder.assign(pour.picture.copper.size(), none);
    one.outlet.assign(pour.picture.copper.size(), none);
    GuardDetail::share_judge(guard, pour, one);
    GuardDetail::place_judge(guard, pour, one);
    one.emitted.assign(from.size(), 0);
    one.absorbed.assign(to.size(), 0);
    pour.judges.push_back(std::move(one));
}

void add_part_judges_for_side(const PourGuard& guard, const World& world, Pour& pour, const std::vector<std::size_t>& side_pins,
                              CutKind kind, bool is_feed, double opp_amps, Nm coarse) {
    std::map<std::string, std::vector<std::size_t>> by_part;
    for (const std::size_t idx : side_pins) {
        if (pour.pins[idx].pads.empty()) continue;
        const std::string& owner = world.item(pour.pins[idx].pads.front()).owner;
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
        if (is_feed) append_pour_judge(guard, pour, group, pour.draw_pins, std::min(part_amps, opp_amps), kind, min_pad_id, coarse);
        else append_pour_judge(guard, pour, pour.feed_pins, group, std::min(part_amps, opp_amps), kind, min_pad_id, coarse);
    }
}

void mark_judge_twins(Pour& pour) {
    for (std::size_t one = 0; one < pour.judges.size(); ++one)
        for (std::size_t earlier = 0; earlier < one && !pour.judges[one].twin; ++earlier) {
            const Judge& first = pour.judges[earlier];
            Judge& second = pour.judges[one];
            second.twin = !first.twin && first.need == second.need && first.cap == second.cap && first.source_room == second.source_room && first.sink_room == second.sink_room &&
                          first.from == second.from && first.to == second.to;
        }
}

void rebuild_judge_touch_mask(Pour& pour) {
    const std::size_t cell_count = pour.picture.copper.size();
    pour.judge_touch_mask.assign(cell_count, 0);
    for (std::size_t ji = 0; ji < pour.judges.size(); ++ji) {
        const Judge& one = pour.judges[ji];
        const std::uint64_t bit = touch_bit(ji);
        for (std::size_t at = 0; at < cell_count; ++at)
            if (one.used[at] || one.source_of[at] != none || one.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
    }
}

Pour build_pour_for_island(const PourGuard& guard, const World& world, std::size_t layer, std::size_t island, const Islands& islands,
                           const std::vector<IslandSide>& feeds, const std::vector<IslandSide>& draws, double fed, double drawn,
                           std::size_t slack, Nm coarse, bool spare, const std::map<int, double>& shares) {
    const Layer& on = world.board().rules.layers[layer];
    Pour pour;
    pour.layer = layer;
    pour.island = island;
    pour.net = islands.net(island);
    pour.reach = islands.reach();
    pour.copper = on.copper;
    pour.least = islands.least();
    pour.slack = slack;
    pour.inner = layer > 0 && layer + 1 < world.board().rules.layers.size();
    const auto share_it = shares.find(pour.net);
    pour.share_ratio = (share_it != shares.end() && share_it->second < 1.0) ? std::max(0.0, share_it->second) : 1.0;
    pour.picture = islands.picture(island);
    init_pour_pins_and_grid(world, layer, island, islands, feeds, draws, pour);
    append_pour_judge(guard, pour, pour.feed_pins, pour.draw_pins, std::min(fed, drawn), CutKind::total, 0, coarse);
    for (const std::size_t feed : pour.feed_pins)
        append_pour_judge(guard, pour, {feed}, pour.draw_pins, std::min(std::abs(pour.pins[feed].amps), drawn), CutKind::feed,
                          pour.pins[feed].pads.empty() ? std::size_t{0} : pour.pins[feed].pads.front(), coarse);
    for (const std::size_t draw : pour.draw_pins)
        append_pour_judge(guard, pour, pour.feed_pins, {draw}, std::min(std::abs(pour.pins[draw].amps), fed), CutKind::draw,
                          pour.pins[draw].pads.empty() ? std::size_t{0} : pour.pins[draw].pads.front(), coarse);
    add_part_judges_for_side(guard, world, pour, pour.feed_pins, CutKind::part_feed, true, drawn, coarse);
    add_part_judges_for_side(guard, world, pour, pour.draw_pins, CutKind::part_draw, false, fed, coarse);
    mark_judge_twins(pour);
    for (Judge& one : pour.judges) {
        GuardDetail::augment_judge(guard, pour, one, spare ? one.cap : one.need);
        GuardDetail::label_judge(guard, one);
    }
    rebuild_judge_touch_mask(pour);
    return pour;
}

void append_lonely_message(const Board& board, std::size_t layer, const Islands& islands, std::size_t island,
                           const std::vector<IslandSide>& sides, double alone, bool no_feed, std::vector<std::string>& lonely) {
    const Layer& on = board.rules.layers[layer];
    std::string pins;
    for (const IslandSide& side : sides)
        for (const std::string& pin : side.load->pins) pins += (pins.empty() ? "" : ", ") + pin;
    lonely.push_back("route: " + board.nets[static_cast<std::size_t>(islands.net(island))].name + " on " + on.name + ": " + pins + " put " + std::to_string(alone) +
                     " A into a piece of its pour that no pin " + (no_feed ? "feeds" : "draws from") + ", so the width that current needs cannot be kept while routing");
}

void build_initial_parallel_groups(const PourGuard& guard, const std::set<int>& multi_nets, std::vector<Pour>& pours,
                                   std::vector<GuardDetail::ParallelGroup>& groups, std::unordered_set<int>& parallel_nets) {
    GuardDetail::GroupMemberMap grouped;
    for (std::size_t pi = 0; pi < pours.size(); ++pi) {
        if (multi_nets.count(pours[pi].net) == 0) continue;
        for (std::size_t ji = 0; ji < pours[pi].judges.size(); ++ji) {
            const Judge& judge = pours[pi].judges[ji];
            grouped[{pours[pi].net, judge.kind, judge.pin_pad}].emplace_back(pi, ji);
        }
    }
    GuardDetail::append_parallel_groups(guard, grouped, false, false, groups);
    for (const GuardDetail::ParallelGroup& group : groups) {
        parallel_nets.insert(group.net);
        for (const GuardDetail::ParallelLeg& leg : group.legs) pours[leg.pour].parallel = true;
    }
}

}

std::vector<std::size_t> GuardDetail::marked(const IslandPicture& picture, const Shape& shape, Nm within) {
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

double GuardDetail::distance_to(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1})), down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return std::sqrt(across * across + down * down);
}

double GuardDetail::min_distance_to_boxes(Point at, const std::vector<Box>& boxes) {
    double best = std::numeric_limits<double>::infinity();
    for (const Box& box : boxes) best = std::min(best, distance_to(at, box));
    return best;
}

void build_pours_for_layer(const PourGuard& guard, const World& world, std::size_t layer, const Islands& islands,
                           const std::vector<const PourLoad*>& carried, const MultiNetContext& multi, Nm widest_probe,
                           Nm coarse, bool spare, const std::map<int, double>& shares, std::vector<Pour>& pours,
                           std::vector<std::string>& lonely) {
    const Board& board = world.board();
    const Layer& on = board.rules.layers[layer];
    const bool inner = layer > 0 && layer + 1 < board.rules.layers.size();
    const Nm reach = islands.reach(), least = islands.least();
    const std::size_t slack = cells_for(static_cast<Nm>(std::ceil(static_cast<double>(widest_probe + 2 * reach) / constants::diagonal_share.value)), coarse) + 2;
    std::map<std::size_t, std::vector<IslandSide>> feeding, drawing;
    collect_load_sides_on_layer(board, layer, islands, carried, multi, coarse, feeding, drawing);
    std::set<std::size_t> touched;
    for (const auto& entry : feeding) touched.insert(entry.first);
    for (const auto& entry : drawing) touched.insert(entry.first);
    for (const std::size_t island : touched) {
        const std::vector<IslandSide>& feeds = feeding[island];
        const std::vector<IslandSide>& draws = drawing[island];
        double fed = 0, drawn = 0;
        for (const IslandSide& side : feeds) fed += std::abs(side.load->amps);
        for (const IslandSide& side : draws) drawn += std::abs(side.load->amps);
        if (feeds.empty() || draws.empty()) {
            if (multi.stack_bridged_islands.count({layer, island}) != 0) continue;
            const double alone = feeds.empty() ? drawn : fed;
            if (width_for(alone, on.copper, inner) <= least) continue;
            append_lonely_message(board, layer, islands, island, feeds.empty() ? draws : feeds, alone, feeds.empty(), lonely);
            continue;
        }
        pours.push_back(build_pour_for_island(guard, world, layer, island, islands, feeds, draws, fed, drawn, slack, coarse, spare, shares));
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
    const Nm widest_probe = compute_widest_probe(board, spare_, coarse);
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
    const MultiNetContext multi = shares.empty()
                                      ? build_multi_net_context(board, net_layer_count, active_layers, island_refs_, all_drilled(), loads, coarse)
                                      : MultiNetContext{};
    for (const std::size_t layer : active_layers)
        build_pours_for_layer(*this, world_, layer, *island_refs_.at(layer), carried_by_layer.at(layer), multi, widest_probe, coarse, spare_, shares, pours_, lonely_);
    if (shares.empty() && !multi.multi_nets.empty()) {
        build_initial_parallel_groups(*this, multi.multi_nets, pours_, groups_, parallel_nets_);
    }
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

}
