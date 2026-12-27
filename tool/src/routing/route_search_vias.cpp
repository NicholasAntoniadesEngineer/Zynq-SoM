#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

Item Search::drill_probe(const Cell& cell) const {
    const Point hub = via_hub_for(cell);
    Item probe = own(via(board_, net_, hub));
    if (spine_via_ > 0) {
        probe.shape = disc(hub, spine_via_);
        probe.drill = spine_drill_;
    } else if (!gang_.empty()) {
        probe.shape = disc(hub, gang_reach_);
        probe.drill = gang_drill_;
    }
    return probe;
}

bool Search::gang_shape_clear(std::size_t layer, const Shape& shape) const {
    const Item probe = own({ItemKind::track, net_, layer, layer, shape, 0, {}, 0});
    if (!within(probe.shape, board_.outline, board_.rules.edge_clearance) || shunned(probe)) return false;
    world_.conflicts_into(probe, flat_arena.scratch, partner_);
    return flat_arena.scratch.empty() || soft(flat_arena.scratch);
}

bool Search::gang_side_clear(const Cell& side, bool alt) const {
    const std::vector<Point>& offsets = alt ? gang_alt_ : gang_;
    if (offsets.empty()) return true;
    const Nm vr = gang_via_half_;
    const Nm side_half = half_at(side);
    const Nm r = std::max(side_half, vr);
    const Point hub = point(side);
    if (r > side_half && !gang_shape_clear(side.layer, disc(hub, r))) return false;
    bool has_center = false;
    std::size_t uncovered = 0;
    double min_nz_dist = std::numeric_limits<double>::infinity();
    for (const Point& offset : offsets) {
        if (offset.x == 0 && offset.y == 0) {
            has_center = true;
            continue;
        }
        const double dist = length_of({0, 0}, offset);
        if (dist < min_nz_dist) min_nz_dist = dist;
        if (dist + static_cast<double>(vr) > static_cast<double>(r)) {
            ++uncovered;
            if (!gang_shape_clear(side.layer, capsule(hub, {hub.x + offset.x, hub.y + offset.y}, r))) return false;
        }
    }
    if (uncovered == 0 && !has_center && std::isfinite(min_nz_dist)) {
        for (const Point& offset : offsets) {
            if (offset.x == 0 && offset.y == 0) continue;
            const double dist = length_of({0, 0}, offset);
            if (dist > min_nz_dist + gang_anchor_tol.value) continue;
            if (gang_shape_clear(side.layer, capsule(hub, {hub.x + offset.x, hub.y + offset.y}, r))) return true;
        }
        return false;
    }
    return true;
}

bool Search::use_alt_gang(const Cell& from_cell, const Cell& to_cell) {
    if (!exact_gang() || gang_alt_.empty()) return false;
    if (gang_side_clear(from_cell, false) && gang_side_clear(to_cell, false) && via_fits(from_cell, false)) return false;
    return gang_side_clear(from_cell, true) && gang_side_clear(to_cell, true) && via_fits(from_cell, true);
}

void Search::push_gang_spoke(Path& path, Point hub, std::size_t layer, Point target, Nm r) {
    const Item spoke = own({ItemKind::track, net_, layer, layer, capsule(hub, target, r), 0, {}, 0});
    if (setup_.soft_from != 0) {
        world_.conflicts_into(spoke, flat_arena.scratch, partner_);
        for (const std::size_t id : flat_arena.scratch)
            append_unique_id(crossed_, id);
    }
    path.items.push_back(spoke);
    path.least_width = path.least_width == 0 ? 2 * r : std::min(path.least_width, 2 * r);
    path.length += length_of(hub, target);
}

void Search::emit_gang_side(Path& path, Point hub, const std::vector<Point>& offsets, const Cell& side, std::optional<Point> adj_pt) {
    const Nm vr = gang_via_half_;
    const Nm r = std::max(half_at(side), vr);
    bool has_center = false;
    std::size_t uncovered = 0;
    double min_nz_dist = std::numeric_limits<double>::infinity();
    for (const Point& offset : offsets) {
        if (offset.x == 0 && offset.y == 0) {
            has_center = true;
            continue;
        }
        const double dist = length_of({0, 0}, offset);
        if (dist < min_nz_dist) min_nz_dist = dist;
        if (dist + static_cast<double>(vr) > static_cast<double>(r)) {
            ++uncovered;
            push_gang_spoke(path, hub, side.layer, {hub.x + offset.x, hub.y + offset.y}, r);
        }
    }
    if (uncovered != 0 || (has_center && (adj_pt.has_value() || offsets.size() <= 1)) || !std::isfinite(min_nz_dist)) return;
    std::optional<Point> best_clear, best_any;
    double best_clear_score = -std::numeric_limits<double>::infinity();
    double best_any_score = -std::numeric_limits<double>::infinity();
    for (const Point& offset : offsets) {
        if (offset.x == 0 && offset.y == 0) continue;
        const double dist = length_of({0, 0}, offset);
        if (dist > min_nz_dist + gang_anchor_tol.value) continue;
        const Point target{hub.x + offset.x, hub.y + offset.y};
        const double score = adj_pt
            ? (static_cast<double>(offset.x) * static_cast<double>(hub.x - adj_pt->x) +
               static_cast<double>(offset.y) * static_cast<double>(hub.y - adj_pt->y)) / dist
            : 0.0;
        if (!best_any || score > best_any_score) {
            best_any = target;
            best_any_score = score;
        }
        if (gang_shape_clear(side.layer, capsule(hub, target, r)) && (!best_clear || score > best_clear_score)) {
            best_clear = target;
            best_clear_score = score;
        }
    }
    if (best_clear) push_gang_spoke(path, hub, side.layer, *best_clear, r);
    else if (best_any) push_gang_spoke(path, hub, side.layer, *best_any, r);
}

void Search::emit_gang(Path& path, const Cell& from_cell, const Cell& to_cell, std::optional<Point> prev_pt, std::optional<Point> next_pt) {
    const Point hub = point(to_cell);
    const std::vector<Point>& offsets = use_alt_gang(from_cell, to_cell) ? gang_alt_ : gang_;
    emit_gang_side(path, hub, offsets, from_cell, prev_pt);
    emit_gang_side(path, hub, offsets, to_cell, next_pt);
    for (const Point& offset : offsets) path.items.push_back(own(via(board_, net_, {hub.x + offset.x, hub.y + offset.y})));
    path.vias += offsets.size() - 1;
}

const std::vector<Item>& Search::gang_vias_at(Point hub, bool alt) const {
    std::vector<Item>& vias = alt ? gang_vias_scratch_alt_ : gang_vias_scratch_;
    const std::vector<Point>& offsets = alt ? gang_alt_ : gang_;
    vias.clear();
    for (const Point& offset : offsets) vias.push_back(own(via(board_, net_, {hub.x + offset.x, hub.y + offset.y})));
    return vias;
}

bool Search::spurned_hub(Point hub, Nm radius) const {
    const Shape disc_at = disc(hub, radius);
    return std::any_of(setup_.spurned.begin(), setup_.spurned.end(), [&](Point spot) {
        return !apart(disc_at, disc(spot, radius), 2 * clearance_);
    });
}

bool Search::off_plane_at(const Item& probe, Point center) const {
    for (std::size_t layer = probe.first; setup_.off_plane && layer <= probe.last; ++layer)
        if (board_.rules.layers[layer].meets(net_, center, probe.shape.radius + clearance_, world_.plane(layer))) return true;
    return false;
}

bool Search::drill_room(const Item& probe) const {
    const Point center = probe.shape.core[0];
    if (shunned(probe) || spurned_hub(center, probe.shape.radius) || off_plane_at(probe, center)) return false;
    return !in_lane(spine_via_ > 0 ? via(board_, net_, center) : probe);
}

bool Search::gang_room(Point hub, const std::vector<Item>& vias) const {
    if (spurned_hub(hub, gang_reach_)) return false;
    for (const Item& v : vias) {
        if (shunned(v) || off_plane_at(v, v.shape.core[0]) || in_lane(v)) return false;
    }
    return true;
}

bool Search::can_defer_via(const Cell& cell) const {
    const Item probe = drill_probe(cell);
    return within(probe.shape, board_.outline, board_.rules.edge_clearance) && world_.guard_quiet(probe);
}

bool Search::gang_has_mask_dam(const std::vector<Item>& vias, Nm dam) const {
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    for (const Item& v : vias)
        if (!world_.has_pad_mask_dam(v, dam, vip_inset)) return false;
    return true;
}

bool Search::gang_large_pad_vip_ok(const std::vector<Item>& vias) const {
    for (const Item& v : vias)
        if (!large_pad_vip_clear(world_, v)) return false;
    return true;
}

namespace {

bool drill_first_conflict_for(const World& world, int net, int partner, const Item& probe, std::size_t* blocker) {
    if (partner == no_net) return world.first_conflict_ignoring(probe, no_net, blocker);
    if (world.has_conflict_matching(
            probe,
            [&](std::size_t id) {
                const Item& other = world.item(id);
                return other.net != partner || other.kind == ItemKind::pad;
            },
            blocker))
        return true;
    Item mirrored = probe;
    mirrored.net = partner;
    return world.has_conflict_matching(
        mirrored,
        [&](std::size_t id) {
            const Item& other = world.item(id);
            return other.net == net && other.kind == ItemKind::pad;
        },
        blocker);
}

}

void Search::drill_conflicts_into(const Item& probe, std::vector<std::size_t>& found) const {
    world_.conflicts_into(probe, found, no_net);
    if (partner_ == no_net) return;
    found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) {
        return world_.item(id).net == partner_ && world_.item(id).kind != ItemKind::pad;
    }), found.end());
    Item mirrored = probe;
    mirrored.net = partner_;
    world_.conflicts_into(mirrored, flat_arena.scratch, no_net);
    for (const std::size_t id : flat_arena.scratch)
        if (world_.item(id).net == net_ && world_.item(id).kind == ItemKind::pad) found.push_back(id);
}

bool Search::collect_gang_conflicts(const std::vector<Item>& vias, std::vector<std::size_t>& found) const {
    found.clear();
    if (setup_.soft_from == 0) {
        std::size_t blocker = 0;
        for (const Item& v : vias) {
            if (!drill_first_conflict_for(world_, net_, partner_, v, setup_.need_blockers ? &blocker : nullptr)) continue;
            if (setup_.need_blockers && (!setup_.ignore_fixed_blockers || blocker >= world_.fixed_count()))
                found.push_back(blocker);
            return true;
        }
        return false;
    }
    for (const Item& v : vias) {
        drill_conflicts_into(v, flat_arena.scratch);
        for (const std::size_t id : flat_arena.scratch) append_unique_id(found, id);
        if (!flat_arena.scratch.empty() && !soft(flat_arena.scratch)) return true;
    }
    return false;
}

void Search::record_deferred_via_blocker(Point hub, const Item& probe, bool gang, bool alt, const std::vector<std::size_t>& found) const {
    if (!setup_.need_blockers) return;
    if (spine_via_ > 0) {
        for (const std::size_t id : found) blockers_.insert(id);
        return;
    }
    FlatArena& arena = flat_arena;
    if (arena.via_blocker_gen.size() < world_.size()) arena.via_blocker_gen.resize(world_.size(), 0);
    if (arena.via_blocker_stamp == 0) arena.via_blocker_stamp = 1;
    const std::uint32_t stamp = arena.via_blocker_stamp;
    bool fresh = false;
    for (const std::size_t id : found) {
        if (arena.via_blocker_gen[id] != stamp && blockers_.count(id) == 0) {
            fresh = true;
            break;
        }
    }
    if (!fresh) return;
    for (const std::size_t id : found) arena.via_blocker_gen[id] = stamp;
    deferred_via_blockers_.push_back({hub, probe, gang, alt, found});
}

std::uint8_t Search::evaluate_gang_orient(Point hub, bool alt, std::vector<std::size_t>& found) {
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const std::vector<Item>& vias = gang_vias_at(hub, alt);
    for (const Item& v : vias)
        if (!within(v.shape, board_.outline, board_.rules.edge_clearance)) return 0;
    if (!gang_room(hub, vias) || !gang_has_mask_dam(vias, mask_dam)) return 0;
    if (collect_gang_conflicts(vias, found)) {
        if (!found.empty()) record_deferred_via_blocker(hub, {}, true, alt, found);
        return 0;
    }
    if (spine_via_ == 0 && !gang_pierces_safely_cached(hub, vias, alt)) return 0;
    if (setup_.need_blockers && !found.empty())
        deferred_via_soft_blockers_.insert(deferred_via_soft_blockers_.end(), found.begin(), found.end());
    const std::uint8_t dam_bit = gang_large_pad_vip_ok(vias) ? 0 : val_tight_dam;
    return static_cast<std::uint8_t>(val_free | (found.empty() ? 0 : val_soft) | dam_bit);
}

std::uint8_t Search::evaluate_via_cell(const Cell& cell, std::vector<std::size_t>& found) {
    const Point hub = via_hub_for(cell);
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    if (exact_gang()) return evaluate_gang_orient(hub, false, found);
    const Item probe = drill_probe(cell);
    if (!within(probe.shape, board_.outline, board_.rules.edge_clearance) || !drill_room(probe)) return 0;
    const Item single = via(board_, net_, hub);
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    if (!world_.has_pad_mask_dam(single, mask_dam, vip_inset)) return 0;
    if (setup_.soft_from == 0) {
        std::size_t blocker = 0;
        if (drill_first_conflict_for(world_, net_, partner_, probe, setup_.need_blockers ? &blocker : nullptr)) {
            if (setup_.need_blockers && (!setup_.ignore_fixed_blockers || blocker >= world_.fixed_count())) {
                found.assign(1, blocker);
                record_deferred_via_blocker(hub, probe, false, false, found);
            }
            return 0;
        }
        found.clear();
    } else {
        drill_conflicts_into(probe, found);
        if (!found.empty() && !soft(found)) {
            record_deferred_via_blocker(hub, probe, false, false, found);
            return 0;
        }
    }
    if (spine_via_ == 0 && !pierces_safely_cached(probe)) {
        if (setup_.need_blockers && setup_.soft_from > 0 && found.empty() &&
            deferred_pour_sites_.size() < static_cast<std::size_t>(deferred_pour_site_cap.value) &&
            std::none_of(deferred_pour_sites_.begin(), deferred_pour_sites_.end(), [&](const Item& prev) {
                return length_of(prev.shape.core[0], probe.shape.core[0]) < pour_blocker_site_spacing.value;
            })) {
            deferred_pour_sites_.push_back(probe);
        }
        return 0;
    }
    if (setup_.need_blockers && !found.empty())
        deferred_via_soft_blockers_.insert(deferred_via_soft_blockers_.end(), found.begin(), found.end());
    const std::uint8_t dam_bit = (spine_via_ > 0 || large_pad_vip_clear(world_, single)) ? 0 : val_tight_dam;
    return static_cast<std::uint8_t>(val_free | (found.empty() ? 0 : val_soft) | dam_bit);
}

bool Search::note_via_probe(const Cell& cell, std::vector<std::size_t>& found, bool& clashes,
                            const std::vector<Item>*& vias, Item& probe, bool& alt) const {
    const Point hub = point(cell);
    alt = false;
    if (exact_gang()) {
        const std::vector<Item>& primary_vias = gang_vias_at(hub, false);
        vias = &primary_vias;
        const bool primary_room = gang_room(hub, primary_vias);
        if (primary_room) {
            clashes = collect_gang_conflicts(primary_vias, found);
            if (!clashes) return true;
        }
        if (!gang_alt_.empty()) {
            const std::vector<Item>& alt_vias = gang_vias_at(hub, true);
            if (gang_room(hub, alt_vias)) {
                std::vector<std::size_t> alt_found;
                const bool alt_clashes = collect_gang_conflicts(alt_vias, alt_found);
                if (!primary_room || !alt_clashes) {
                    vias = &alt_vias;
                    found = std::move(alt_found);
                    clashes = alt_clashes;
                    alt = true;
                    return true;
                }
            }
        }
        return primary_room;
    }
    probe = drill_probe(cell);
    if (!drill_room(probe)) return false;
    drill_conflicts_into(probe, found);
    clashes = !found.empty() && !soft(found);
    return true;
}

bool Search::via_fits(const Cell& cell, bool alt) {
    if (alt && (!exact_gang() || gang_alt_.empty())) return false;
    const Key key = cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}});
    const auto known = drill_.find(key);
    if (known != drill_.end()) return (known->second & val_free) != 0;
    std::vector<std::size_t> found;
    const std::uint8_t val = alt ? evaluate_gang_orient(point(cell), true, found) : evaluate_via_cell(cell, found);
    if ((val & val_soft) != 0) soft_drill_[key] = std::move(found);
    drill_.emplace(key, val);
    return (val & val_free) != 0;
}

std::int64_t Search::dam_toll(const Cell& cell, bool alt) const {
    const auto found = drill_.find(cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}}));
    return found != drill_.end() && (found->second & val_tight_dam) != 0 ? pad_dam_toll_ : 0;
}

std::optional<std::pair<std::size_t, std::size_t>> Search::span() const {
    const ViaKind& kind = board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].via];
    return std::make_pair(kind.first, kind.last);
}

std::vector<std::size_t> Search::track_conflicts(const Cell& cell) const {
    const Point at = point(cell);
    if (at.x < window_.x0 || at.x > window_.x1 || at.y < window_.y0 || at.y > window_.y1) return {};
    Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
    if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) return {};
    std::vector<std::size_t> found = world_.conflicts(probe);
    if (partner_ != no_net)
        found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_; }), found.end());
    return found;
}

SearchResult Search::result(std::optional<Path> path) const {
    std::vector<std::size_t> pour_ids;
    std::unordered_set<std::size_t> pour_seen;
    if (setup_.need_blockers && (!path || (setup_.collect_pour_blockers_on_soft && !crossed_.empty()))) {
        for (const Item& p : deferred_pour_sites_)
            for (const std::size_t id : world_.pour_pierce_blockers(p, setup_.soft_from, setup_.firm))
                if (pour_seen.insert(id).second) pour_ids.push_back(id);
    }
    if (setup_.need_blockers && (!path || setup_.collect_pour_blockers_on_soft)) {
        for (const std::size_t id : deferred_via_soft_blockers_) blockers_.insert(id);
    }
    if (!path && setup_.need_blockers) {
        for (const DeferredViaBlocker& d : deferred_via_blockers_) {
            if (std::all_of(d.ids.begin(), d.ids.end(), [&](std::size_t id) { return blockers_.count(id) != 0; })) continue;
            const bool ok = d.gang ? gang_pierces_safely_cached(d.hub, gang_vias_at(d.hub, d.alt), d.alt) : pierces_safely_cached(d.probe);
            if (ok)
                for (const std::size_t id : d.ids) blockers_.insert(id);
        }
    }
    SearchResult out;
    out.path = std::move(path);
    out.pour_blockers = pour_ids;
    if (setup_.need_blockers && (!out.path || (setup_.collect_pour_blockers_on_soft && !crossed_.empty())))
        out.pour_probes = deferred_pour_sites_;
    const bool merge_pour = !out.path && setup_.need_blockers;
    const std::size_t pour_count = merge_pour ? pour_ids.size() : 0;
    if (merge_pour) out.blockers = std::move(pour_ids);
    out.blockers.reserve(pour_count + blockers_.size());
    for (const std::size_t id : blockers_) {
        if (merge_pour && pour_seen.count(id) != 0) continue;
        out.blockers.push_back(id);
    }
    std::sort(out.blockers.begin() + static_cast<std::ptrdiff_t>(pour_count), out.blockers.end());
    out.crossed = crossed_;
    out.opened = opened_;
    out.exhausted = exhausted_;
    return out;
}

Path Search::build_path_from_steps(const std::vector<TraceStep>& steps) {
    Path path;
    std::size_t from = 0;
    const auto flush = [&](std::size_t to) {
        if (to == from) return;
        const Point a = point(steps[from].cell), b = point(steps[to].cell);
        Nm half = halves_[steps[from].cell.layer];
        for (std::size_t step = from; step <= to; ++step) half = std::min(half, half_at(steps[step].cell));
        path.items.push_back(own({ItemKind::track, net_, steps[from].cell.layer, steps[from].cell.layer, capsule(a, b, half), 0, {}, 0}));
        path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
        path.length += length_of(a, b);
        from = to;
    };
    for (std::size_t index = 1; index < steps.size(); ++index) {
        if (steps[index].cell.layer != steps[index - 1].cell.layer) {
            flush(index - 1);
            if (steps[index].jumped) {
                const Point before = point(steps[index - 1].cell), hub = steps[index].hub, after = point(steps[index].cell);
                const std::size_t from_layer = steps[index - 1].cell.layer;
                const std::size_t to_layer = steps[index].cell.layer;
                const bool omit_before = before == hub || in_same_vip_pad(from_layer, before, hub);
                const bool omit_after = hub == after || in_same_vip_pad(to_layer, after, hub);
                if (!omit_before) {
                    const Nm half = half_at(steps[index - 1].cell);
                    path.items.push_back(own({ItemKind::track, net_, from_layer, from_layer, capsule(before, hub, half), 0, {}, 0}));
                    path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
                    path.length += length_of(before, hub);
                }
                Item v = own(via(board_, net_, hub));
                if (steps[index].flipped) v.guard = 1;
                path.items.push_back(v);
                if (!omit_after) {
                    const Nm half = half_at(steps[index].cell);
                    path.items.push_back(own({ItemKind::track, net_, to_layer, to_layer, capsule(hub, after, half), 0, {}, 0}));
                    path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
                    path.length += length_of(hub, after);
                }
            } else if (gang_.empty()) {
                path.items.push_back(own(via(board_, net_, point(steps[index].cell))));
            } else {
                const std::optional<Point> prev_pt = (index >= 2 && steps[index - 2].cell.layer == steps[index - 1].cell.layer)
                                                         ? std::optional<Point>{point(steps[index - 2].cell)}
                                                         : std::nullopt;
                const std::optional<Point> next_pt = (index + 1 < steps.size() && steps[index + 1].cell.layer == steps[index].cell.layer)
                                                         ? std::optional<Point>{point(steps[index + 1].cell)}
                                                         : std::nullopt;
                emit_gang(path, steps[index - 1].cell, steps[index].cell, prev_pt, next_pt);
            }
            ++path.vias;
            from = index;
            continue;
        }
        if (index + 1 < steps.size() && steps[index + 1].cell.layer == steps[index].cell.layer &&
            steps[index + 1].heading == steps[index].heading &&
            half_at(steps[index + 1].cell) == half_at(steps[index].cell) &&
            half_at(steps[index].cell) == half_at(steps[index - 1].cell))
            continue;
        flush(index);
    }
    return path;
}

}
