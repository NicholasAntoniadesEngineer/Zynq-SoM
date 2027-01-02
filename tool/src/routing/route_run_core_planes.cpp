#include "route_run_core_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_set>

namespace schgen::route::run_detail {
namespace {

std::vector<Point> collect_busbar_anchors(const World& world, const std::vector<std::size_t>& cluster_ids) {
    const Board& board = world.board();
    std::vector<Point> anchors;
    for (const std::size_t id : cluster_ids) {
        if (!world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::via && stands_in_own_plane(board, it)) anchors.push_back(it.shape.core[0]);
    }
    return anchors;
}

std::vector<std::size_t> busbar_candidate_layers(const World& world, int net, const std::vector<std::size_t>& cluster_ids,
                                                 Point v0, std::size_t preferred_layer) {
    const Board& board = world.board();
    std::vector<std::size_t> layers;
    for (const std::size_t id : cluster_ids) {
        if (!world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::track && it.shape.count >= 2 &&
            board.rules.layers[it.first].kind == LayerKind::signal && board.routable(net, it.first) &&
            (it.shape.core[0] == v0 || it.shape.core[1] == v0)) {
            if (std::find(layers.begin(), layers.end(), it.first) == layers.end()) layers.push_back(it.first);
        }
    }
    if (preferred_layer < board.rules.layers.size() && board.rules.layers[preferred_layer].kind == LayerKind::signal &&
        board.routable(net, preferred_layer) && std::find(layers.begin(), layers.end(), preferred_layer) == layers.end()) {
        layers.push_back(preferred_layer);
    }
    if (layers.empty()) {
        for (const std::size_t fl : {std::size_t{0}, board.rules.layers.size() - 1}) {
            if (fl < board.rules.layers.size() && board.rules.layers[fl].kind == LayerKind::signal && board.routable(net, fl) &&
                std::find(layers.begin(), layers.end(), fl) == layers.end()) {
                layers.push_back(fl);
            }
        }
    }
    return layers;
}

bool large_pad_inset_ok(const World& world, int net, const Item& drilled, Nm large_span, Nm large_inset) {
    if (!world.board().rules.pad_vias) return true;
    bool ok = true;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != net || other.first != other.last) return true;
        if (other.first < drilled.first || other.first > drilled.last) return true;
        const Box b = other.shape.bound();
        if (b.x1 - b.x0 < large_span || b.y1 - b.y0 < large_span) return true;
        if (!touching(drilled.shape, other.shape)) return true;
        if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + large_inset)) {
            ok = false;
            return false;
        }
        return true;
    });
    return ok;
}

std::vector<Point> busbar_candidate_sites(Point v0, Point focus_pt, Nm via_pitch, Nm radius_mult) {
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    std::vector<Point> sites;
    for (Nm mult = 1; mult <= radius_mult; ++mult) {
        const Nm step_pitch = mult * via_pitch;
        for (const auto& [dx, dy] : dirs) {
            sites.push_back({v0.x + static_cast<Nm>(std::llround(dx * static_cast<double>(step_pitch))),
                             v0.y + static_cast<Nm>(std::llround(dy * static_cast<double>(step_pitch)))});
        }
    }
    std::stable_sort(sites.begin(), sites.end(), [&](Point a, Point b) { return length_of(a, focus_pt) < length_of(b, focus_pt); });
    return sites;
}

bool try_busbar_site(World& world, int net, Point v0, std::size_t face_layer, Point v1, Nm bus_half,
                     Nm dam, Nm vip_inset, Nm large_span, Nm large_inset, bool enforce_large_inset,
                     std::vector<std::size_t>& out_added, double& out_len, std::vector<Point>& spurned) {
    const Board& board = world.board();
    const Item cand = via(board, net, v1);
    if (!within(cand.shape, board.outline, board.rules.edge_clearance) || has_same_via(world, cand) || world.conflict(cand) ||
        !world.pierces_safely(cand) || !world.pours_admit(cand) || !world.has_pad_mask_dam(cand, dam, vip_inset) ||
        !via_vip_inset_ok(world, cand))
        return false;
    if (enforce_large_inset && !large_pad_inset_ok(world, net, cand, large_span, large_inset)) return false;
    bool lands = false;
    for (std::size_t layer = cand.first; layer <= cand.last; ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(net) &&
            on.holds(net, v1, cand.shape.radius, world.plane(layer)) && world.lands_on_main_plane(layer, cand)) {
            lands = true;
            break;
        }
    }
    if (!lands) return false;
    const Item bus{ItemKind::track, net, face_layer, face_layer, capsule(v0, v1, bus_half), 0, {}, 0};
    if (!within(bus.shape, board.outline, board.rules.edge_clearance) || world.conflict(bus) || track_crosses_split(board, bus))
        return false;
    const std::size_t bus_mark = world.mark();
    const std::size_t bus_id = world.add(bus);
    if (world.conflict(cand) || !world.pours_admit(cand)) {
        world.rollback(bus_mark);
        return false;
    }
    const std::size_t via_id = world.add(cand);
    if (!laid_sound(world, bus_mark, {bus_id, via_id})) return false;
    out_added.push_back(bus_id);
    out_added.push_back(via_id);
    out_len += length_of(v0, v1);
    spurned.push_back(v1);
    return true;
}

bool try_busbar_layer(World& world, int net, const SearchSetup& drop, double amps, Point v0, std::size_t face_layer,
                      const std::vector<Point>& sites, std::vector<std::size_t>& out_added, double& out_len,
                      std::vector<Point>& spurned) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = drop.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm large_span = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm large_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    const Nm full_w = std::max({entry.track, net_entry.min_track, drop.min_track,
                                amps > 0 ? width_for(amps, board.rules.layers[face_layer].copper,
                                                     face_layer > 0 && face_layer + 1 < board.rules.layers.size())
                                         : Nm{0}});
    const Nm neck_w = std::max({board.rules.least_track, net_entry.min_track, stub_floor_width(board, entry)});
    std::vector<Nm> widths{full_w};
    if (neck_w > 0 && neck_w < full_w) widths.push_back(neck_w);
    for (const Nm try_w : widths) {
        const Nm bus_half = (try_w + 1) / 2;
        for (const bool enforce_large_inset : {true, false}) {
            for (const Point& v1 : sites) {
                if (try_busbar_site(world, net, v0, face_layer, v1, bus_half, dam, vip_inset,
                                    large_span, large_inset, enforce_large_inset, out_added, out_len, spurned))
                    return true;
            }
        }
    }
    return false;
}

}

std::vector<std::size_t> copper_from(const World& world, int net, std::vector<std::size_t> queue) {
    std::unordered_set<std::size_t> seen(queue.begin(), queue.end());
    for (std::size_t next = 0; next < queue.size(); ++next)
        world.each_meeting(world.item(queue[next]), [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.net != net || other.sense || !seen.insert(id).second) return;
            queue.push_back(id);
        });
    std::sort(queue.begin(), queue.end());
    return queue;
}

std::size_t total_stated_pads_on_net(const Board& board, int net) {
    std::size_t count = 0;
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad || pad.net != net) continue;
        if (board.pin_current.find(pad.owner) != board.pin_current.end() && board.taps.count(pad.owner) == 0) ++count;
    }
    return count;
}

bool planted_in_plane(const Board& board, const Item& pad) {
    const Point centre = centre_of(pad);
    for (std::size_t layer = pad.first; layer <= pad.last; ++layer)
        if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(centre) == pad.net) return true;
    return false;
}

PlaneClusterStatus plane_cluster_status(const World& world, int net, const std::vector<std::size_t>& seeds) {
    PlaneClusterStatus out;
    const Board& board = world.board();
    std::vector<std::size_t> clean_seeds;
    clean_seeds.reserve(seeds.size());
    for (const std::size_t id : seeds)
        if (world.present(id) && !world.item(id).sense) clean_seeds.push_back(id);
    if (!clean_seeds.empty()) {
        for (const std::size_t id : copper_from(world, net, clean_seeds)) {
            const Item& item = world.item(id);
            if (item.sense || item.net != net) continue;
            if (item.kind == ItemKind::pad) {
                out.planted = out.planted || planted_in_plane(board, item);
                const auto stated = board.pin_current.find(item.owner);
                if (stated == board.pin_current.end() || board.taps.count(item.owner) != 0) continue;
                const std::size_t n = std::max<std::size_t>(1, pads_named(board, item));
                const double share = stated->second / static_cast<double>(n);
                out.signed_amps += share;
                out.magnitude += std::abs(share);
                ++out.stated_count;
                continue;
            }
            if (item.kind == ItemKind::via && stands_in_own_plane(board, item)) {
                ++out.plane_vias;
                out.min_drill = out.min_drill == 0 ? item.drill : std::min(out.min_drill, item.drill);
            }
        }
    }
    if (out.min_drill == 0 && net != no_net && static_cast<std::size_t>(net) < board.nets.size())
        out.min_drill = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via].drill;
    return out;
}

bool plane_cluster_sound(const World& world, int net, const std::vector<std::size_t>& seeds, std::size_t total_stated_on_net) {
    const Board& board = world.board();
    if (std::none_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(net); }))
        return true;
    const PlaneClusterStatus st = plane_cluster_status(world, net, seeds);
    return st.stated_count == 0 || st.planted || st.stated_count == total_stated_on_net || st.plane_vias >= st.needed();
}

std::vector<std::size_t> standalone_plane_vias(const World& world, int net, const std::unordered_set<std::size_t>& skip) {
    const Board& board = world.board();
    std::vector<std::size_t> out;
    for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
        if (skip.count(id) != 0 || !world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::via && it.net == net && stands_in_own_plane(board, it)) out.push_back(id);
    }
    return out;
}

void trim_local_lean_tree(const World& world, Point origin, std::vector<std::size_t>& tree) {
    std::vector<std::size_t> present;
    present.reserve(tree.size());
    std::unordered_set<std::size_t> seen;
    seen.reserve(tree.size());
    for (const std::size_t id : tree)
        if (world.present(id) && seen.insert(id).second) present.push_back(id);
    const std::size_t max_targets = static_cast<std::size_t>(constants::plane_lean_max_targets.value);
    if (present.size() <= max_targets) {
        tree = std::move(present);
        return;
    }
    const double local_reach = constants::plane_lean_local_reach.value;
    const std::size_t min_targets = std::min(static_cast<std::size_t>(constants::plane_lean_min_targets.value), present.size());
    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(present.size());
    for (const std::size_t id : present) scored.emplace_back(length_of(origin, centre_of(world.item(id))), id);
    const auto mid = std::partition(scored.begin(), scored.end(), [&](const auto& entry) { return entry.first <= local_reach; });
    const std::size_t in_reach = static_cast<std::size_t>(mid - scored.begin());
    const std::size_t keep = std::clamp(in_reach, min_targets, max_targets);
    if (in_reach != keep) std::nth_element(scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(keep), scored.end());
    scored.resize(keep);
    std::sort(scored.begin(), scored.end());
    tree.clear();
    tree.reserve(scored.size());
    for (const auto& entry : scored) tree.push_back(entry.second);
}

bool try_compact_busbar_around(World& world, int net, const SearchSetup& drop, double amps, Point focus_pt,
                               const std::vector<std::size_t>& cluster_ids, std::size_t preferred_layer,
                               Nm radius_mult, std::vector<std::size_t>& out_added, double& out_len,
                               std::vector<Point>& spurned) {
    const std::vector<Point> anchors = collect_busbar_anchors(world, cluster_ids);
    if (anchors.empty()) return false;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const ViaKind& vk = board.rules.vias[entry.via];
    const Nm pitch_margin = static_cast<Nm>(constants::power_busbar_pitch_margin.value);
    const Nm via_pitch = std::max(vk.drill + board.rules.hole_spacing, vk.pad) + pitch_margin;
    for (const Point& v0 : anchors) {
        const std::vector<std::size_t> layers = busbar_candidate_layers(world, net, cluster_ids, v0, preferred_layer);
        const std::vector<Point> sites = busbar_candidate_sites(v0, focus_pt, via_pitch, radius_mult);
        for (const std::size_t face_layer : layers) {
            if (try_busbar_layer(world, net, drop, amps, v0, face_layer, sites, out_added, out_len, spurned)) return true;
        }
    }
    return false;
}

}
