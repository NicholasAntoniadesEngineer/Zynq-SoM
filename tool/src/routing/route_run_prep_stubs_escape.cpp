#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

std::vector<std::size_t> try_inward_plane_join(World& world, const SearchSetup& setup, const Exit& exit, Nm width,
                                               const std::vector<std::size_t>& planted) {
    const Board& board = world.board();
    const Item& pad = board.fixed[exit.pad];
    for (Nm reach = exit.length / 2 + setup.pitch; reach <= exit.length / 2 + setup.neck; reach += setup.pitch) {
        const Point at = exit.along_x ? Point{exit.centre.x - exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y - exit.sign * reach};
        const auto joins = std::find_if(planted.begin(), planted.end(), [&](std::size_t id) {
            const Item& item = board.fixed[id];
            return item.kind == ItemKind::pad && item.first <= pad.first && pad.first <= item.last && touching(disc(at, (width + 1) / 2), item.shape);
        });
        if (joins != planted.end()) {
            const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
            if (world.conflict(link)) break;
            const std::size_t mark = world.mark();
            const std::vector<std::size_t> joined{world.add(link)};
            if (laid_sound(world, mark, joined)) return joined;
            break;
        }
        const Item probe{ItemKind::track, pad.net, pad.first, pad.first, disc(at, (width + 1) / 2), 0, {}, 0};
        for (const std::size_t other_id : world.meeting(probe)) {
            const Item& other = world.item(other_id);
            if (other.kind != ItemKind::via || other.net != pad.net || other.sense || !stands_in_own_plane(board, other)) continue;
            const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, other.shape.core[0], (width + 1) / 2), 0, {}, 0};
            if (world.conflict(link)) continue;
            const std::size_t mark = world.mark();
            const std::vector<std::size_t> joined{world.add(link)};
            if (laid_sound(world, mark, joined)) return joined;
        }
    }
    return {};
}

}

std::vector<std::size_t> turned_in_escape(World& world, const SearchSetup& setup, const Exit& exit, bool to_plane,
                                          const std::vector<std::size_t>& planted) {
    const Board& board = world.board();
    const Item& pad = board.fixed[exit.pad];
    const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm floor = stub_floor_width(board, entry);
    Nm width = std::max({floor, std::min(entry.track, exit.narrow), net_entry.min_track});
    for (; width > floor; width -= static_cast<Nm>(constants::stub_step.value)) {
        const Point probe_end = exit.along_x ? Point{exit.centre.x - exit.sign * (exit.length / 2 + setup.pitch), exit.centre.y}
                                             : Point{exit.centre.x, exit.centre.y - exit.sign * (exit.length / 2 + setup.pitch)};
        if (!world.conflict(Item{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, probe_end, (width + 1) / 2), 0, {}, 0})) break;
    }
    width = std::max(width, floor);
    if (to_plane) {
        const std::vector<std::size_t> joined = try_inward_plane_join(world, setup, exit, width, planted);
        if (!joined.empty()) return joined;
    }
    const Nm base_start = exit.length / 2 + board.rules.vias[entry.via].pad / 2;
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    for (Nm reach = base_start + dam; reach <= base_start + setup.neck; reach += setup.pitch) {
        const Point at = exit.along_x ? Point{exit.centre.x - exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y - exit.sign * reach};
        const Item drilled = via(board, pad.net, at);
        const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
        if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) ||
            !world.has_pad_mask_dam(drilled, dam, vip_inset) || !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled))
            continue;
        bool lands = false;
        const bool fouls = !world.pierces_safely(drilled);
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance)) lands = true;
        }
        if (fouls || (to_plane && !lands)) continue;
        const std::size_t mark = world.mark();
        const std::size_t first = world.add(link);
        const std::vector<std::size_t> escape = has_same_via(world, drilled) ? std::vector<std::size_t>{first} : std::vector<std::size_t>{first, world.add(drilled)};
        if (laid_sound(world, mark, escape)) return escape;
    }
    return {};
}

std::vector<std::size_t> turned_out_plane_escape(World& world, const SearchSetup& setup, const Exit& exit) {
    const Board& board = world.board();
    const Item& pad = board.fixed[exit.pad];
    const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm floor = stub_floor_width(board, entry);
    Nm width = std::max({floor, std::min(entry.track, exit.narrow), net_entry.min_track});
    for (; width > floor; width -= static_cast<Nm>(constants::stub_step.value)) {
        if (!world.conflict(Item{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, exit.end, (width + 1) / 2), 0, {}, 0})) break;
    }
    width = std::max(width, floor);
    const Nm base_start = exit.length / 2 + board.rules.vias[entry.via].pad / 2;
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    for (Nm reach = base_start + dam; reach <= base_start + setup.neck; reach += setup.pitch) {
        const Point at = exit.along_x ? Point{exit.centre.x + exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y + exit.sign * reach};
        const Item drilled = via(board, pad.net, at);
        const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
        if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) ||
            !world.has_pad_mask_dam(drilled, dam, vip_inset) || !world.pierces_safely(drilled) || !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled))
            continue;
        bool lands = false;
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer))) lands = true;
        }
        if (!lands) continue;
        const std::size_t mark = world.mark();
        const std::size_t first = world.add(link);
        const std::vector<std::size_t> escape = has_same_via(world, drilled) ? std::vector<std::size_t>{first} : std::vector<std::size_t>{first, world.add(drilled)};
        if (laid_sound(world, mark, escape)) return escape;
    }
    return {};
}

bool try_vip_plane_stub(World& world, const SearchSetup& setup, const NetClass& entry, std::size_t id,
                        const Exit& exit, PlacedStub& placed) {
    const Board& board = world.board();
    const Item& pad = board.fixed[id];
    const Point at = exit.centre;
    const Item drilled = via(board, pad.net, at);
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm min_inset = std::max(vip_inset, static_cast<Nm>(vip_min_inset.value));
    bool lands = false;
    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(pad.net) &&
            on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer)) &&
            world.lands_on_main_plane(layer, drilled)) {
            lands = true;
            break;
        }
    }
    if (!lands || !contains_disc(pad.shape, at, drilled.shape.radius + min_inset) ||
        !within(drilled.shape, board.outline, board.rules.edge_clearance) ||
        has_same_via(world, drilled) || world.conflict(drilled) ||
        !world.via_connects_plane(drilled) || !world.pierces_safely(drilled) ||
        !world.pours_admit(drilled) || !world.has_pad_mask_dam(drilled, dam, min_inset))
        return false;
    const std::size_t mark = world.mark();
    const std::vector<std::size_t> vip_items{world.add(drilled)};
    if (!laid_sound(world, mark, vip_items)) return false;
    placed = {vip_items, false, true, true};
    return true;
}

namespace {

bool outer_via_clear_of_stubs(const Item& drilled, const Item& pad, Nm clearance,
                              const std::map<std::size_t, Item>& stub_of) {
    for (const auto& [other_id, other_stub] : stub_of) {
        if (other_stub.first != pad.first || other_stub.net == pad.net) continue;
        if (!apart(drilled.shape, other_stub.shape, clearance)) return false;
    }
    return true;
}

}

bool try_outer_stub_via(World& world, const SearchSetup& setup, const State& state, const NetClass& entry,
                        const Exit& exit, const Item& laid, const std::map<std::size_t, Item>& stub_of,
                        PlacedStub& placed) {
    const Board& board = world.board();
    const Item& pad = board.fixed[exit.pad];
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm min_outer = exit.length / 2 + board.rules.vias[entry.via].pad / 2 + dam;
    const Nm max_sweep = std::min(setup.neck, static_cast<Nm>(constants::lane_length.value));
    for (Nm reach = min_outer; reach <= min_outer + max_sweep; reach += setup.pitch) {
        const Point site = exit.along_x ? Point{exit.centre.x + exit.sign * reach, exit.centre.y}
                                        : Point{exit.centre.x, exit.centre.y + exit.sign * reach};
        const Item drilled = via(board, state.job.net, site);
        if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled).has_value() ||
            !world.pierces_safely(drilled) || !world.has_pad_mask_dam(drilled, dam, vip_inset) ||
            !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled) ||
            !outer_via_clear_of_stubs(drilled, pad, entry.clearance, stub_of))
            continue;
        bool site_lands = false;
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(state.job.net) &&
                on.holds(state.job.net, site, drilled.shape.radius + entry.clearance, world.plane(layer)) &&
                world.lands_on_main_plane(layer, drilled))
                site_lands = true;
        }
        if (state.job.plane && !site_lands) continue;
        Item stem = laid;
        stem.shape = capsule(exit.centre, site, laid.shape.radius);
        if (world.conflict(stem)) continue;
        const std::size_t holed = world.mark();
        std::vector<std::size_t> items{world.add(stem)};
        if (!has_same_via(world, drilled)) items.push_back(world.add(drilled));
        if (laid_sound(world, holed, items)) {
            placed.items = std::move(items);
            placed.drilled = true;
            placed.lands = site_lands;
            return true;
        }
    }
    return false;
}

}
