#include "route_search_internal.hpp"

namespace schgen::route {

namespace search_detail {

namespace {

Point find_drop_seed(const World& world, const std::vector<std::size_t>& sources, Point centre) {
    Point seed = centre;
    double farthest_tip = 0;
    for (std::size_t idx = 1; idx < sources.size(); ++idx) {
        const Item& src = world.item(sources[idx]);
        if (src.kind != ItemKind::track) continue;
        for (std::size_t end = 0; end < src.shape.count; ++end) {
            const Point tip = src.shape.core[end];
            const double dist = length_of(tip, centre);
            if (dist > farthest_tip) {
                farthest_tip = dist;
                seed = tip;
            }
        }
    }
    return seed;
}

struct PlaneDropState {
    const World& world;
    const Board& board;
    const NetClass& entry;
    const SearchSetup& setup;
    int net;
    const Item& pad;
    const std::vector<std::size_t>& sources;
    Point centre;
    Point seed;
    int effective_net;
    Nm mask_dam;
    std::size_t quad_count;
    std::size_t quad_cap;
    std::size_t pour_site_cap;

    SearchResult result;
    std::string refused;
    double refused_at = 0;
    std::size_t tried = 0;
    std::optional<SearchResult> best_soft;
    std::size_t best_soft_nets = 0;
    std::unordered_set<SiteKey, SiteKeyHash> failed_geom, failed_pour;
    std::vector<std::size_t> pour_blockers;
    std::unordered_set<std::size_t> pour_blocker_seen;
    std::vector<Point> pour_blocker_pts;
    std::vector<Item> pour_probes;
    std::size_t pour_blocker_sites = 0;

    PlaneDropState(const World& world_in, const Board& board_in, const NetClass& entry_in, const SearchSetup& setup_in,
                   int net_in, const Item& pad_in, const std::vector<std::size_t>& sources_in, Point centre_in, Point seed_in)
        : world(world_in), board(board_in), entry(entry_in), setup(setup_in), net(net_in), pad(pad_in), sources(sources_in),
          centre(centre_in), seed(seed_in),
          effective_net(net_carries_plane(board_in, net_in) ? net_in : no_net),
          mask_dam(static_cast<Nm>(constants::pad_mask_dam.value)),
          quad_count(static_cast<std::size_t>(constants::drop_quadrants.value)),
          quad_cap(static_cast<std::size_t>(constants::drop_quadrant_cap.value)),
          pour_site_cap(static_cast<std::size_t>(pour_blocker_site_cap.value)) {}

    void refuse(Point at, const std::string& why) {
        if (!refused.empty()) return;
        refused = "nearest refused site " + std::to_string(layout::to_mm(at.x)) + "," + std::to_string(layout::to_mm(at.y)) + ": " + why;
        refused_at = length_of(at, centre);
    }

    std::string conflict_note(std::size_t id) const {
        const Item& item = world.item(id);
        return std::string(kind_name(item.kind)) + " " + item.owner + " of " +
               (item.net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(item.net)].name);
    }

    std::size_t distinct_nets(const std::vector<std::size_t>& ids) const {
        std::set<int> seen;
        for (const std::size_t id : ids)
            if (world.present(id) && world.item(id).net != net) seen.insert(world.item(id).net);
        return seen.size();
    }

    std::size_t quadrant_of(Point at) const {
        const Nm dx = at.x - centre.x, dy = at.y - centre.y;
        if (std::abs(dx) >= std::abs(dy)) return dx >= 0 ? 0 : 1;
        return dy >= 0 ? 2 : quad_count - 1;
    }

    void attach_soft_probes(SearchResult& sr) const {
        if (!setup.collect_pour_blockers_on_soft || sr.crossed.empty()) return;
        for (const Item& p : pour_probes) append_unique_probe(sr.pour_probes, p);
    }

    bool has_same_drill(const Item& probe, Point at) const {
        bool hit = false;
        world.each_meeting(probe, [&](std::size_t id) {
            if (world.item(id).drill > 0 && world.item(id).shape.core[0] == at) {
                hit = true;
                return false;
            }
            return true;
        });
        return hit;
    }

    void record_pour_blocker(const Item& probe) {
        if (setup.soft_from == 0 || pour_blocker_sites >= pour_site_cap) return;
        bool copper_clear = true;
        world.conflicts_into(probe, flat_arena.scratch, no_net);
        for (const std::size_t id : flat_arena.scratch) {
            if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id)) {
                copper_clear = false;
                break;
            }
        }
        if (!copper_clear || has_same_drill(probe, probe.shape.core[0])) return;
        const bool spaced = std::none_of(pour_blocker_pts.begin(), pour_blocker_pts.end(), [&](Point pt) {
            return length_of(pt, probe.shape.core[0]) < pour_blocker_site_spacing.value;
        });
        if (!spaced) return;
        pour_blocker_pts.push_back(probe.shape.core[0]);
        pour_probes.push_back(probe);
        ++pour_blocker_sites;
        for (const std::size_t id : world.pour_pierce_blockers(probe, setup.soft_from, setup.firm))
            if (pour_blocker_seen.insert(id).second) pour_blockers.push_back(id);
    }

    bool check_site_geometry(Point at, bool require_dam, Nm vip_inset, const Item& probe, const SiteKey& sk) {
        if (!within(probe.shape, board.outline, board.rules.edge_clearance)) {
            failed_geom.insert(sk);
            return false;
        }
        std::uint32_t holds_mask = 0;
        for (std::size_t layer = probe.first; layer <= probe.last; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::plane &&
                board.rules.layers[layer].holds(net, at, probe.shape.radius + entry.clearance, world.plane(layer)))
                holds_mask |= (std::uint32_t{1} << layer);
        if (holds_mask == 0) {
            failed_geom.insert(sk);
            return false;
        }
        if (std::any_of(setup.spurned.begin(), setup.spurned.end(), [&](Point spot) {
                return !apart(probe.shape, disc(spot, probe.shape.radius), 2 * entry.clearance);
            })) {
            failed_geom.insert(sk);
            return false;
        }
        if (setup.soft_from == 0 && !setup.lanes.empty()) {
            const Nm keep = std::max(probe.shape.radius, probe.drill > 0 ? probe.drill / 2 + board.rules.hole_clearance : Nm{0});
            const Shape guard = disc(at, keep);
            for (const Lane& lane : setup.lanes) {
                if (lane.net == net || lane.layer == 0 || lane.layer + 1 >= board.rules.layers.size()) continue;
                if (lane.layer < probe.first || lane.layer > probe.last) continue;
                if (touching(guard, rectangle(lane.box))) {
                    failed_geom.insert(sk);
                    return false;
                }
            }
        }
        if (require_dam && !world.has_pad_mask_dam(probe, mask_dam, vip_inset)) return false;
        bool on_main = false;
        for (std::size_t layer = probe.first; layer <= probe.last && !on_main; ++layer)
            if ((holds_mask & (std::uint32_t{1} << layer)) != 0 && world.lands_on_main_plane(layer, probe)) on_main = true;
        if (!on_main) {
            failed_geom.insert(sk);
            return false;
        }
        return true;
    }

    bool check_site_conflicts(const Item& probe, Point at, const SiteKey& sk, std::vector<std::size_t>& via_crossed) {
        if (setup.soft_from == 0) {
            std::size_t blocker = 0;
            if (world.first_conflict_ignoring(probe, no_net, &blocker)) {
                failed_geom.insert(sk);
                result.blockers.push_back(blocker);
                refuse(at, conflict_note(blocker));
                return false;
            }
        } else {
            world.conflicts_into(probe, flat_arena.scratch, no_net);
            for (const std::size_t id : flat_arena.scratch) {
                if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id)) {
                    failed_geom.insert(sk);
                    result.blockers.push_back(id);
                    refuse(at, conflict_note(id));
                    return false;
                }
                via_crossed.push_back(id);
            }
        }
        if (has_same_drill(probe, at)) {
            failed_geom.insert(sk);
            return false;
        }
        return true;
    }

    bool bridge_segment_ok(const Item& seg, std::vector<std::size_t>& seg_crossed) const {
        if (!within(seg.shape, board.outline, board.rules.edge_clearance)) return false;
        for (const std::size_t sid : setup.shun) {
            if (!world.present(sid)) continue;
            const Item& other = world.item(sid);
            if (other.first <= seg.last && seg.first <= other.last && touching(seg.shape, other.shape)) return false;
        }
        if (setup.soft_from == 0) return !world.first_conflict_ignoring(seg, no_net);
        world.conflicts_into(seg, flat_arena.scratch, no_net);
        for (const std::size_t id : flat_arena.scratch) {
            if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id)) return false;
            seg_crossed.push_back(id);
        }
        return true;
    }

    bool try_bridge_empty_drop(Point at, const SearchSetup& aimed, SearchResult& found) const {
        const Nm full_w = std::max(effective_track_width(world, aimed, net), board.rules.least_track);
        const Nm narrow_w = std::max(neck_floor_for(board, aimed, net, std::numeric_limits<Nm>::max()), board.rules.least_track);
        const std::array<Nm, 2> widths{full_w, narrow_w};
        for (std::size_t wi = 0; wi < widths.size(); ++wi) {
            if (wi > 0 && widths[wi] == widths[0]) continue;
            const Nm try_w = widths[wi];
            for (const std::size_t id : sources) {
                const Item& src = world.item(id);
                if (src.first > pad.first || pad.first > src.last) continue;
                const Box sb = src.shape.bound();
                Point anchor{std::clamp(at.x, sb.x0, sb.x1), std::clamp(at.y, sb.y0, sb.y1)};
                if (!touching(disc(anchor, 0), src.shape)) anchor = Point{(sb.x0 + sb.x1) / 2, (sb.y0 + sb.y1) / 2};
                if (anchor == at) continue;
                Item seg = track(board, net, pad.first, anchor, at);
                seg.shape = capsule(anchor, at, try_w / 2);
                std::vector<std::size_t> seg_crossed;
                if (!touching(seg.shape, src.shape) || !bridge_segment_ok(seg, seg_crossed)) continue;
                found.path->items.push_back(seg);
                found.path->length = length_of(anchor, at);
                found.path->least_width = try_w;
                found.crossed.insert(found.crossed.end(), seg_crossed.begin(), seg_crossed.end());
                return true;
            }
        }
        return false;
    }

    std::optional<SearchResult> consider(Point at, bool require_dam, Nm vip_inset, bool force_narrow, bool defer_capped,
                                         std::size_t site_limit, std::vector<std::size_t>& quad_fails, std::vector<Point>& deferred) {
        const SiteKey sk{at.x, at.y};
        if (failed_geom.count(sk) != 0 || failed_pour.count(sk) != 0) return std::nullopt;
        const Item probe = via(board, net, at);
        if (!check_site_geometry(at, require_dam, vip_inset, probe, sk)) return std::nullopt;
        if (!world_pierces_safely_cached(world, probe, effective_net, effective_net)) {
            failed_pour.insert(sk);
            refuse(at, "the pour guard, as a hole there would leave a pour narrower than its current needs");
            record_pour_blocker(probe);
            return std::nullopt;
        }
        std::vector<std::size_t> via_crossed;
        if (!check_site_conflicts(probe, at, sk, via_crossed)) return std::nullopt;
        const bool touches_source = std::any_of(sources.begin(), sources.end(), [&](std::size_t id) {
            const Item& source = world.item(id);
            return source.first <= probe.last && probe.first <= source.last && touching(probe.shape, source.shape);
        });
        if (touches_source) {
            ++tried;
            SearchResult landed = result;
            landed.path = Path{{via(board, net, at)}, 0, 1, 0};
            landed.crossed.insert(landed.crossed.end(), via_crossed.begin(), via_crossed.end());
            if (via_crossed.empty()) return landed;
            const std::size_t count = distinct_nets(landed.crossed);
            if (count <= 1) {
                attach_soft_probes(landed);
                return landed;
            }
            if (!best_soft || count < best_soft_nets) {
                best_soft = std::move(landed);
                best_soft_nets = count;
            }
            return std::nullopt;
        }
        const std::size_t q = quadrant_of(at);
        if (defer_capped && quad_fails[q] >= quad_cap) {
            if (deferred.size() < site_limit) deferred.push_back(at);
            return std::nullopt;
        }
        ++tried;
        SearchSetup aimed = setup;
        if (force_narrow) aimed.narrowest = true;
        const double away = length_of(at, centre);
        aimed.budget = std::max(static_cast<std::size_t>(constants::budget_floor.value),
                                static_cast<std::size_t>(static_cast<double>(setup.budget) * away / constants::budget_span.value));
        SearchResult found = find_path_to(world, aimed, net, sources, at, pad.first);
        result.opened += found.opened;
        result.exhausted = result.exhausted || found.exhausted;
        result.blockers.insert(result.blockers.end(), found.blockers.begin(), found.blockers.end());
        result.crossed.insert(result.crossed.end(), found.crossed.begin(), found.crossed.end());
        if (!found.path) {
            if (setup.soft_from > 0)
                for (const Item& p : found.pour_probes) append_unique_probe(pour_probes, p, pour_site_cap);
            ++quad_fails[q];
            return std::nullopt;
        }
        snap_end_to_point(world, aimed, *found.path, false, at);
        if (found.path->items.empty() && !try_bridge_empty_drop(at, aimed, found)) {
            ++quad_fails[q];
            return std::nullopt;
        }
        const Nm vip_std = static_cast<Nm>(constants::vip_edge_inset.value);
        if (vip_inset > vip_std && found.path->length > constants::large_pad_vip_detour_cap.value) {
            ++quad_fails[q];
            return std::nullopt;
        }
        found.path->items.push_back(via(board, net, at));
        ++found.path->vias;
        found.opened = result.opened;
        found.crossed.insert(found.crossed.end(), via_crossed.begin(), via_crossed.end());
        if (via_crossed.empty() && found.crossed.empty()) return found;
        const std::size_t count = distinct_nets(found.crossed);
        if (!best_soft || count < best_soft_nets) {
            best_soft = std::move(found);
            best_soft_nets = count;
        }
        ++quad_fails[q];
        return std::nullopt;
    }

    Nm outer_drop_reach() const {
        const Nm full = static_cast<Nm>(constants::budget_span.value);
        const Nm drill = board.rules.vias[entry.via].drill;
        if (setup.surface || setup.soft_from != 0 || board.references.count(net) != 0 ||
            setup.amps >= constants::power_redundant_via_amps.value ||
            (setup.amps > 0.0 && vias_for(setup.amps, drill) > 1))
            return full;
        std::size_t inner_sig = 0;
        for (std::size_t l = 1; l + 1 < board.rules.layers.size(); ++l)
            if (board.rules.layers[l].kind == LayerKind::signal) ++inner_sig;
        if (inner_sig < static_cast<std::size_t>(hv_outer_min_inner_signal_layers.value)) return full;
        return std::min(full, static_cast<Nm>(plane_drop_outer_reach_nm.value));
    }

    std::optional<SearchResult> run_pass(bool require_dam, Nm vip_inset, bool force_narrow) {
        const Nm pitch = setup.pitch, reach = outer_drop_reach();
        const Nm column = (seed.x - board.outline.x0 + pitch / 2) / pitch;
        const Nm row = (seed.y - board.outline.y0 + pitch / 2) / pitch;
        const std::size_t site_limit = require_dam ? static_cast<std::size_t>(constants::drop_sites_max.value) : static_cast<std::size_t>(constants::drop_sites.value);
        tried = 0;
        std::vector<std::size_t> quad_fails(quad_count, 0);
        std::vector<Point> deferred;
        const auto all_quads_capped = [&]() {
            return require_dam && deferred.size() >= site_limit &&
                   std::all_of(quad_fails.begin(), quad_fails.end(), [&](std::size_t count) { return count >= quad_cap; });
        };
        for (Nm ring = 0; ring * pitch <= reach && tried < site_limit && result.opened < setup.budget && !all_quads_capped(); ++ring) {
            for (const auto& [across, down] : ring_offsets(ring)) {
                if (tried >= site_limit || result.opened >= setup.budget || all_quads_capped()) break;
                const Point at{board.outline.x0 + (column + across) * pitch, board.outline.y0 + (row + down) * pitch};
                if (auto found = consider(at, require_dam, vip_inset, force_narrow, require_dam, site_limit, quad_fails, deferred)) return found;
            }
        }
        for (const Point at : deferred) {
            if (tried >= site_limit || result.opened >= setup.budget) break;
            if (auto found = consider(at, require_dam, vip_inset, force_narrow, false, site_limit, quad_fails, deferred)) return found;
        }
        if (best_soft) {
            best_soft->opened = result.opened;
            attach_soft_probes(*best_soft);
            return *best_soft;
        }
        return std::nullopt;
    }

    std::optional<SearchResult> try_ep_vip_array(Nm vip_inset, Nm ep_min, Nm ep_sep, Nm via_rad, const ViaKind& vk) {
        const Box pad_box = pad.shape.bound();
        if (!board.rules.pad_vias || vip_inset <= 0 || pad.first != pad.last || board.references.count(net) == 0 ||
            pad_box.x1 - pad_box.x0 < ep_min || pad_box.y1 - pad_box.y0 < ep_min)
            return std::nullopt;
        const Nm off_x = (pad_box.x1 - pad_box.x0) / static_cast<Nm>(quad_count);
        const Nm off_y = (pad_box.y1 - pad_box.y0) / static_cast<Nm>(quad_count);
        if (2 * off_x < ep_sep || 2 * off_y < ep_sep) return std::nullopt;
        const Nm group_rad = off_x + off_y + via_rad;
        const Nm group_drill = 2 * (off_x + off_y) + vk.drill;
        const Item group_probe{ItemKind::via, net, vk.first, vk.last, disc(centre, group_rad), group_drill, {}, 0};
        if (!world.pierces_safely(group_probe)) return std::nullopt;
        const std::array grid_pts{
            Point{centre.x - off_x, centre.y - off_y}, Point{centre.x + off_x, centre.y - off_y},
            Point{centre.x - off_x, centre.y + off_y}, Point{centre.x + off_x, centre.y + off_y}
        };
        std::vector<Item> array_vias;
        for (const Point pt : grid_pts) {
            if (!contains_disc(pad.shape, pt, via_rad + vip_inset)) continue;
            std::vector<std::size_t> q_fails(quad_count, 0);
            std::vector<Point> q_def;
            if (auto hit = consider(pt, true, vip_inset, false, false, 1, q_fails, q_def);
                hit && hit->path && hit->path->items.size() == 1 && hit->crossed.empty()) {
                array_vias.push_back(hit->path->items.front());
            }
        }
        if (array_vias.size() < 2) return std::nullopt;
        SearchResult grouped;
        grouped.opened = result.opened;
        grouped.path = Path{std::move(array_vias), 0, 0};
        grouped.path->vias = grouped.path->items.size();
        return grouped;
    }

    void finalize_failure(Nm reach) {
        if (!pour_probes.empty()) result.pour_probes = std::move(pour_probes);
        if (!pour_blockers.empty()) {
            result.pour_blockers = pour_blockers;
            std::vector<std::size_t> merged = std::move(pour_blockers);
            std::unordered_set<std::size_t> existing_blockers(merged.begin(), merged.end());
            merged.reserve(merged.size() + result.blockers.size());
            for (const std::size_t id : result.blockers)
                if (existing_blockers.insert(id).second) merged.push_back(id);
            result.blockers = std::move(merged);
        }
        result.note = tried > 0
            ? "no way to any of the " + std::to_string(tried) + " nearest places for a via to its plane"
            : "no place for a via to its plane within " + std::to_string(layout::to_mm(reach)) + " mm" +
              (refused.empty() ? "" : ", " + refused + " (" + std::to_string(layout::to_mm(static_cast<Nm>(refused_at))) + " mm away)");
    }
};

}

}

SearchResult find_plane_drop(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources) {
    if (sources.empty()) throw RouteError("route: a plane drop needs a source");
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Item& pad = world.item(sources.front());
    const Box bound = pad.shape.bound();
    const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    const Point seed = search_detail::find_drop_seed(world, sources, centre);
    search_detail::PlaneDropState state(world, board, entry, setup, net, pad, sources, centre, seed);
    const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
    const Nm large_span_nm = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm large_inset_nm = static_cast<Nm>(constants::large_pad_vip_inset.value);
    const ViaKind& vk = board.rules.vias[entry.via];
    const Nm via_rad = vk.pad / 2;
    const bool large_pad = pad.first == pad.last && bound.x1 - bound.x0 >= large_span_nm && bound.y1 - bound.y0 >= large_span_nm;
    const Nm ep_min = static_cast<Nm>(search_detail::ep_vip_min_span.value);
    const Nm ep_sep = std::max({vk.pad + entry.clearance, vk.drill + board.rules.hole_spacing, (vk.drill + vk.pad) / 2 + board.rules.hole_clearance}) + 1;
    std::vector<std::pair<bool, Nm>> tiers;
    if (large_pad && large_inset_nm > vip_inset_nm) tiers.emplace_back(true, large_inset_nm);
    tiers.emplace_back(true, vip_inset_nm);
    for (const auto& [require_dam, vip_inset] : tiers) {
        if (require_dam)
            if (auto grouped = state.try_ep_vip_array(vip_inset, ep_min, ep_sep, via_rad, vk)) return *grouped;
        if (board.rules.pad_vias && contains_disc(pad.shape, centre, via_rad + vip_inset)) {
            std::vector<std::size_t> direct_fails(state.quad_count, 0);
            std::vector<Point> direct_deferred;
            if (auto direct = state.consider(centre, require_dam, vip_inset, false, false, 1, direct_fails, direct_deferred)) return *direct;
        }
        if (auto found = state.run_pass(require_dam, vip_inset, false)) return *found;
        if (state.result.opened >= setup.budget) {
            state.result.exhausted = true;
            break;
        }
        if (require_dam && !state.result.exhausted && !setup.narrowest) {
            if (auto found = state.run_pass(true, vip_inset, true)) return *found;
            if (state.result.opened >= setup.budget) {
                state.result.exhausted = true;
                break;
            }
        }
    }
    state.finalize_failure(static_cast<Nm>(constants::budget_span.value));
    return state.result;
}

}
