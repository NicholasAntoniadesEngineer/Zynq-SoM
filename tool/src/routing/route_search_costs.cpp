#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

int Search::under(const Cell& cell) {
    const Key key = cell_key(cell);
    const auto known = under_.find(key);
    if (known != under_.end()) return known->second;
    const int ground = world_.ground_under(cell.layer, point(cell));
    under_.emplace(key, ground);
    return ground;
}

bool Search::parts_core(const Cell& from, const Cell& to, int before, int after, bool check_box) const {
    if (before > 0 && after == 0) return !world_.gap_holds(to.layer, point(to), net_);
    if (before > 0 ? after != before : before < 0 && after < 0) return true;
    if (before <= 0) return false;
    const Point p0 = point(from), p1 = point(to);
    if (check_box) {
        const Nm pad = (spine_half_ > 0 && pair_offset_ > 0) ? (pair_offset_ + 1) : 0;
        const Box seg_box{std::min(p0.x, p1.x) - pad, std::min(p0.y, p1.y) - pad, std::max(p0.x, p1.x) + pad, std::max(p0.y, p1.y) + pad};
        if (world_.plane_box_uniform(to.layer, seg_box, before)) return false;
    }
    const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
    const int middle = world_.ground_under(to.layer, mid);
    if (middle == 0 ? !world_.gap_holds(to.layer, mid, net_) : middle != before) return true;
    if (spine_half_ > 0 && pair_offset_ > 0) {
        const double span = length_of(p0, p1);
        if (span > 0) {
            const Nm ox = static_cast<Nm>(std::llround(-static_cast<double>(p1.y - p0.y) / span * static_cast<double>(pair_offset_)));
            const Nm oy = static_cast<Nm>(std::llround(static_cast<double>(p1.x - p0.x) / span * static_cast<double>(pair_offset_)));
            for (const Point base : {mid, p1}) {
                for (const Nm s : {Nm{-1}, Nm{1}}) {
                    const Point probe{base.x + s * ox, base.y + s * oy};
                    const int g = world_.ground_under(to.layer, probe);
                    if (g == 0 ? !world_.gap_holds(to.layer, probe, net_) : g != before) return true;
                }
            }
        }
    }
    return false;
}

bool Search::parts(const Cell& from, const Cell& to) {
    const std::optional<std::size_t> ref = world_.ref_layer(to.layer);
    if (!ref || board_.rules.layers[*ref].regions.empty()) return false;
    return parts_core(from, to, under(from), under(to), true);
}

std::uint8_t Search::evaluate_open_probe(const Cell& cell, std::vector<std::size_t>& scratch, std::vector<std::size_t>* soft_out) const {
    const Point at = point(cell);
    if (at.x < window_.x0 || at.x > window_.x1 || at.y < window_.y0 || at.y > window_.y1) return 0;
    const Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
    if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) return 0;
    if (setup_.soft_from == 0) {
        if (!setup_.need_blockers) return world_.first_conflict_ignoring(probe, partner_) || shunned(probe) ? 0 : val_free;
        std::size_t blocker = 0;
        if (!world_.first_conflict_ignoring(probe, partner_, &blocker)) return shunned(probe) ? 0 : val_free;
        blockers_.insert(blocker);
        return 0;
    }
    world_.conflicts_into(probe, scratch, partner_);
    if (scratch.empty()) return shunned(probe) ? 0 : val_free;
    if (setup_.need_blockers)
        for (const std::size_t id : scratch) blockers_.insert(id);
    if (soft(scratch) && !shunned(probe)) {
        if (soft_out != nullptr) *soft_out = scratch;
        return static_cast<std::uint8_t>(val_free | val_soft);
    }
    return 0;
}

bool Search::open_cell(const Cell& cell) {
    const Key key = cell_key(cell);
    const auto known = legal_.find(key);
    if (known != legal_.end()) return known->second;
    std::vector<std::size_t> soft_ids;
    const std::uint8_t val = evaluate_open_probe(cell, flat_arena.scratch, &soft_ids);
    const bool free = (val & val_free) != 0;
    if ((val & val_soft) != 0) soft_[key] = std::move(soft_ids);
    legal_.emplace(key, free);
    return free;
}

bool Search::guarded_step_clear(const Cell& from, const Cell& to) const {
    const Nm seg_half = std::max(half_at(from), half_at(to));
    const Item seg = own({ItemKind::track, net_, to.layer, to.layer, capsule(point(from), point(to), seg_half), 0, {}, 0});
    if (!within(seg.shape, board_.outline, board_.rules.edge_clearance) || shunned(seg)) return false;
    if (setup_.soft_from == 0) return !world_.first_conflict_ignoring(seg, partner_);
    world_.conflicts_into(seg, flat_arena.scratch, partner_);
    return std::all_of(flat_arena.scratch.begin(), flat_arena.scratch.end(), [&](std::size_t id) {
        return id >= setup_.soft_from && !is_firm(id);
    });
}

bool Search::pair_clear_probes(const Cell& cell, int heading, int side) const {
    const Point at = point(cell);
    for (const int which : {1, -1}) {
        const double by = static_cast<double>(side * which) * static_cast<double>(pair_offset_);
        const Point centre = beside(at, heading, by);
        const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
        if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) return false;
    }
    return true;
}

bool Search::pair_clear(const Cell& cell, int heading, int side) {
    const Key key = posed_key(cell, heading, side);
    const auto known = paired_.find(key);
    if (known != paired_.end()) return known->second;
    const bool clear = pair_clear_probes(cell, heading, side);
    paired_.emplace(key, clear);
    return clear;
}

bool Search::corner_clear_probes(const Cell& cell, int from, int to, int side) const {
    const Point at = point(cell), origin{0, 0};
    const Point before = beside(origin, from, static_cast<double>(pair_offset_));
    const Point after = beside(origin, to, static_cast<double>(pair_offset_));
    const double reach = static_cast<double>(pair_offset_) * static_cast<double>(pair_offset_);
    const double scale = reach / (reach + static_cast<double>(before.x) * static_cast<double>(after.x) +
                                  static_cast<double>(before.y) * static_cast<double>(after.y));
    for (const int which : {1, -1}) {
        const double by = static_cast<double>(side * which) * scale;
        const Point centre{at.x + static_cast<Nm>(std::llround(static_cast<double>(before.x + after.x) * by)),
                           at.y + static_cast<Nm>(std::llround(static_cast<double>(before.y + after.y) * by))};
        const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
        if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) return false;
    }
    return true;
}

bool Search::corner_clear(const Cell& cell, int from, int to, int side) {
    const Key key = posed_key(cell, from, side) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(to);
    const auto known = cornered_.find(key);
    if (known != cornered_.end()) return known->second;
    const bool clear = corner_clear_probes(cell, from, to, side);
    cornered_.emplace(key, clear);
    return clear;
}

bool Search::clear_of_drills_at(const Cell& cell, int heading, int side, Point first_drill, Point second_drill) const {
    const Point at = point(cell);
    const double reach = static_cast<double>(side) * static_cast<double>(pair_offset_);
    return length_of(beside(at, heading, reach), second_drill) >= static_cast<double>(pair_keep_) &&
           length_of(beside(at, heading, -reach), first_drill) >= static_cast<double>(pair_keep_);
}

bool Search::clear_of_drills(const Cell& cell, int heading, int side, const Visit& from) const {
    return clear_of_drills_at(cell, heading, side, from.first_drill, from.second_drill);
}

bool Search::bound_segment_clear(Point from, Point to, std::size_t layer) const {
    if (!bound_) return true;
    const std::optional<std::size_t> ref = world_.ref_layer(layer);
    if (!ref || board_.rules.layers[*ref].regions.empty()) return true;
    const int from_under = world_.ground_under(layer, from);
    if (from_under > 0) {
        const Box seg_box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
        if (world_.plane_box_uniform(layer, seg_box, from_under)) return true;
    }
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / static_cast<double>(setup_.pitch)) + 1);
    int before = from_under;
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world_.ground_under(layer, at);
        if (before > 0 && here == 0 ? !world_.gap_holds(layer, at, net_) : before > 0 ? here != before : before < 0 && here < 0) return false;
        before = here;
    }
    return true;
}

bool Search::via_point_fits(Point pt, int which) const {
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    const Item probe = via(board_, which > 0 ? net_ : partner_, pt);
    return within(probe.shape, board_.outline, board_.rules.edge_clearance) && !in_lane(probe) &&
           world_.clear_of(probe) && world_.has_pad_mask_dam(probe, mask_dam, vip_inset) && world_.via_connects_plane(probe);
}

bool Search::pair_drills(const Cell& hub, int heading, int side) {
    const Key key = posed_key({hub.column, hub.row, 0}, heading, side);
    const auto known = drilled_.find(key);
    if (known != drilled_.end()) return known->second;
    const Point at = point(hub);
    const double by = static_cast<double>(side) * static_cast<double>(pair_apart_) / 2;
    const Point first_pt = beside(at, heading, by);
    const Point second_pt = beside(at, heading, -by);
    const bool clear = via_point_fits(first_pt, 1) && via_point_fits(second_pt, -1) &&
                       pair_pierces_safely_cached(via(board_, net_, first_pt), via(board_, partner_, second_pt));
    drilled_.emplace(key, clear);
    return clear;
}

bool Search::soft(const std::vector<std::size_t>& found) const {
    return setup_.soft_from != 0 &&
           std::all_of(found.begin(), found.end(), [&](std::size_t id) {
               return id >= setup_.soft_from && !is_firm(id);
           });
}

std::int64_t Search::toll(const std::vector<std::size_t>& ids, const std::vector<std::size_t>* held) const {
    std::int64_t cost = 0;
    std::vector<int> entered;
    for (const std::size_t id : ids) {
        const int net = world_.item(id).net;
        if (std::find(entered.begin(), entered.end(), net) != entered.end()) continue;
        if (held != nullptr && std::any_of(held->begin(), held->end(), [&](std::size_t other) { return world_.item(other).net == net; })) continue;
        entered.push_back(net);
        const double factor = setup_.tolls != nullptr && net >= 0 && static_cast<std::size_t>(net) < setup_.tolls->size()
                                  ? (*setup_.tolls)[static_cast<std::size_t>(net)]
                                  : 1.0;
        cost += static_cast<std::int64_t>(static_cast<double>(cross_) * factor);
    }
    return cost;
}

std::int64_t Search::crossing(const Cell& from, const Cell& cell, std::int64_t step_len) const {
    const auto found = soft_.find(cell_key(cell));
    if (found == soft_.end()) return 0;
    const auto before = soft_.find(cell_key(from));
    const std::int64_t entry_toll = toll(found->second, before == soft_.end() ? nullptr : &before->second);
    std::int64_t step_toll = 0;
    if (setup_.overlap_step_ratio > 0.0) {
        const std::int64_t active_toll = toll(found->second, nullptr);
        step_toll = static_cast<std::int64_t>(std::llround(
            static_cast<double>(active_toll) * setup_.overlap_step_ratio *
            static_cast<double>(step_len) / static_cast<double>(straight)));
    }
    return ride_ + entry_toll + step_toll;
}

std::int64_t Search::drilling(const Cell& cell, bool alt) const {
    const auto found = soft_drill_.find(cell_key({cell.column, cell.row, alt ? std::size_t{1} : std::size_t{0}}));
    return found == soft_drill_.end() ? 0 : toll(found->second, nullptr);
}

std::int64_t Search::stray(const Cell& cell, std::int64_t length) const {
    if (way_ == nullptr || setup_.guide->on(*way_, point(cell), cell.layer)) return 0;
    return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
}

std::int64_t Search::hist_step(const Cell& cell, std::int64_t length) const {
    if (setup_.history == nullptr) return 0;
    const float h = setup_.history->track_at(cell.layer, point(cell));
    if (h <= 0) return 0;
    std::int64_t cost = static_cast<std::int64_t>(std::llround(static_cast<double>(length) * static_cast<double>(h) * constants::congestion_weight.value));
    if (cost > 0 && setup_.overlap_hist_mult > 0.0 && cross_ > 0) {
        const auto found = soft_.find(cell_key(cell));
        if (found != soft_.end()) {
            const std::int64_t active_toll = toll(found->second, nullptr);
            if (active_toll > 0)
                cost = static_cast<std::int64_t>(std::llround(
                    static_cast<double>(cost) * (1.0 + setup_.overlap_hist_mult *
                                                 (static_cast<double>(active_toll) / static_cast<double>(cross_)))));
        }
    }
    return cost;
}

std::int64_t Search::hist_via(const Cell& cell) const {
    if (setup_.history == nullptr) return 0;
    const float h = setup_.history->via_at(point(cell));
    return h <= 0 ? 0 : static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * static_cast<double>(h) * constants::congestion_via_weight.value));
}

std::int64_t Search::ref_mismatch_toll(std::size_t from_layer, std::size_t to_layer, Point at) const {
    if ((!bound_ && spine_half_ == 0) || world_.ref_layer(from_layer) == world_.ref_layer(to_layer)) return 0;
    const int from_net = world_.ref_net_at(from_layer, at);
    const int to_net = world_.ref_net_at(to_layer, at);
    if (from_net != no_net && from_net == to_net) return 0;
    return static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * constants::ref_plane_mismatch_toll.value));
}

std::int64_t Search::xtalk_cost(XtalkMask mask, int heading, std::int64_t length) {
    if (mask.coplanar == 0 && mask.broadside == 0) return 0;
    const std::uint8_t bit = static_cast<std::uint8_t>(std::uint8_t{1} << (heading % (directions / 2)));
    std::int64_t cost = 0;
    if ((mask.coplanar & bit) != 0) cost += static_cast<std::int64_t>(std::llround(static_cast<double>(length) * constants::xtalk_coplanar_weight.value));
    if ((mask.broadside & bit) != 0) cost += static_cast<std::int64_t>(std::llround(static_cast<double>(length) * constants::xtalk_broadside_weight.value));
    return cost;
}

std::int64_t Search::xtalk_step(const Cell& cell, int heading, std::int64_t length) {
    if (!xtalk_active_) return 0;
    const Key key = cell_key(cell);
    auto found = xtalk_.find(key);
    if (found == xtalk_.end())
        found = xtalk_.emplace(key, world_.xtalk_axes(cell.layer, point(cell), net_, partner_, xtalk_coplanar_, xtalk_broadside_)).first;
    return xtalk_cost(found->second, heading, length);
}

bool Search::arriving_ok(const Cell& cell, int heading, bool gated_end) const {
    if (!oriented_) return true;
    if (!gated_end && end_heading_ != undirected) {
        int diff = std::abs(heading - end_heading_);
        diff = std::min(diff, directions - diff);
        if (diff > sharpest) return false;
    }
    if (!tolled_ends_ || gated_end) return true;
    const Point gp = point(cell);
    if (length_of(gp, end_to_) < static_cast<double>(setup_.pitch)) return true;
    const std::size_t h = static_cast<std::size_t>(heading);
    return static_cast<Nm>(step_x[h]) * (end_to_.x - gp.x) + static_cast<Nm>(step_y[h]) * (end_to_.y - gp.y) >= 0;
}

bool Search::start_heading_allowed(const Cell& cell, int heading, bool gated_start) const {
    if (gated_start) return heading == start_heading_;
    if (oriented_ && start_heading_ != undirected) {
        int diff = std::abs(heading - start_heading_);
        diff = std::min(diff, directions - diff);
        if (diff > sharpest) return false;
    }
    if (oriented_ && tolled_ends_) {
        const Point sp = point(cell);
        if (length_of(sp, end_from_) >= static_cast<double>(setup_.pitch)) {
            const std::size_t h = static_cast<std::size_t>(heading);
            if (static_cast<Nm>(step_x[h]) * (sp.x - end_from_.x) + static_cast<Nm>(step_y[h]) * (sp.y - end_from_.y) < 0) return false;
        }
    }
    return true;
}

bool Search::plane_carried(int net) const {
    return (net == net_ && net_on_plane_) || (net == partner_ && partner_on_plane_) ||
           (net != net_ && net != partner_ && net_carries_plane(board_, net));
}

std::unordered_map<PierceKey, bool, PierceHash>& Search::ensure_pierce_cache() const {
    return ensure_flat_pierce_cache(world_, net_on_plane_ ? net_ : no_net);
}

bool Search::pierces_safely_cached(const Item& probe) const {
    return world_pierces_safely_cached(world_, probe, net_on_plane_ ? net_ : no_net, plane_carried(probe.net) ? probe.net : no_net);
}

bool Search::gang_pierces_safely_cached(Point hub, const std::vector<Item>& vias, bool alt) const {
    if (vias.empty()) return true;
    if (vias.size() == 1) return pierces_safely_cached(vias.front());
    auto& cache = ensure_pierce_cache();
    const Item& sample = vias.front();
    const PierceKey key{sample.first, sample.last, vias.size(), sample.shape.radius, sample.drill, hub.x, hub.y,
                        plane_carried(sample.net) ? sample.net : no_net, static_cast<std::uint8_t>(alt ? 1 : 0)};
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    const bool ok = world_.pours_admit_group(vias);
    if (cache.size() < static_cast<std::size_t>(pierce_cache_cap.value)) cache.emplace(key, ok);
    return ok;
}

bool Search::pair_pierces_safely_cached(const Item& first_via, const Item& second_via) const {
    FlatSpineArena& arena = spine_arena;
    const PlaneGrid* plane0 = board_.rules.layers.empty() ? nullptr : world_.plane(0);
    const int effective_net = net_on_plane_ ? net_ : no_net;
    const int effective_partner = partner_on_plane_ ? partner_ : no_net;
    if (arena.pair_pierce_world != &world_ || arena.pair_pierce_board != &board_ || arena.pair_pierce_plane != plane0 ||
        arena.pair_pierce_hole_changes != world_.hole_changes() ||
        arena.pair_pierce_net != effective_net || arena.pair_pierce_partner != effective_partner) {
        arena.pair_pierce_cache.clear();
        arena.pair_pierce_world = &world_;
        arena.pair_pierce_board = &board_;
        arena.pair_pierce_plane = plane0;
        arena.pair_pierce_hole_changes = world_.hole_changes();
        arena.pair_pierce_net = effective_net;
        arena.pair_pierce_partner = effective_partner;
    }
    const auto sig_of = [&](const Item& v) {
        return ViaSig{v.shape.core[0].x, v.shape.core[0].y, v.shape.radius, v.drill, v.first, v.last, plane_carried(v.net) ? v.net : no_net};
    };
    ViaSig a = sig_of(first_via);
    ViaSig b = sig_of(second_via);
    if (b < a) std::swap(a, b);
    const PairPierceKey key{a, b};
    const auto found = arena.pair_pierce_cache.find(key);
    if (found != arena.pair_pierce_cache.end()) return found->second;
    const bool ok = world_.pours_admit_group({first_via, second_via});
    if (arena.pair_pierce_cache.size() < static_cast<std::size_t>(pair_pierce_cache_cap.value))
        arena.pair_pierce_cache.emplace(key, ok);
    return ok;
}

}
