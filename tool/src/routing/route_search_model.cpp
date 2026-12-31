#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

namespace {

bool endpoint_touches_other(const World& world, int net, std::size_t self_id, std::size_t layer, Point tip) {
    bool touched = false;
    const Item probe{ItemKind::track, net, layer, layer, disc(tip, 0), 0, {}, 0};
    world.each_meeting(probe, [&](std::size_t oid) {
        if (oid == self_id) return true;
        const Item& other = world.item(oid);
        if (other.net != net || other.kind == ItemKind::keepout) return true;
        if (other.first > layer || layer > other.last) return true;
        if (touching(other.shape, probe.shape)) {
            touched = true;
            return false;
        }
        return true;
    });
    return touched;
}

bool cell_touches_other(const World& world, int net, std::size_t self_id, std::size_t layer, Point at, bool any_track) {
    bool touched = false;
    const Item probe{ItemKind::track, net, layer, layer, disc(at, 0), 0, {}, 0};
    world.each_meeting(probe, [&](std::size_t oid) {
        if (oid == self_id) return true;
        const Item& other = world.item(oid);
        if (other.net != net || other.kind == ItemKind::keepout) return true;
        if (!any_track && other.kind != ItemKind::pad && other.kind != ItemKind::via) return true;
        if (other.first > layer || layer > other.last) return true;
        if (touching(other.shape, probe.shape)) {
            touched = true;
            return false;
        }
        return true;
    });
    return touched;
}

__int128 dist2_pt(Point a, Point b) {
    const __int128 dx = static_cast<__int128>(a.x) - b.x;
    const __int128 dy = static_cast<__int128>(a.y) - b.y;
    return dx * dx + dy * dy;
}

void build_firm_bits(const std::vector<std::size_t>& firm, std::size_t soft_from, std::size_t world_size,
                     std::vector<std::uint64_t>& bits, std::size_t& base, std::size_t& bit_len) {
    if (soft_from == 0 || firm.empty()) return;
    std::size_t lo = std::numeric_limits<std::size_t>::max();
    std::size_t hi = 0;
    for (const std::size_t id : firm) {
        if (id < soft_from || id >= world_size) continue;
        lo = std::min(lo, id);
        hi = std::max(hi, id);
    }
    if (lo > hi) return;
    constexpr std::size_t word_bits = std::numeric_limits<std::uint64_t>::digits;
    base = lo;
    bit_len = hi - lo + 1;
    bits.assign((bit_len + word_bits - 1) / word_bits, 0);
    for (const std::size_t id : firm) {
        if (id < lo || id > hi) continue;
        const std::size_t off = id - lo;
        bits[off / word_bits] |= (std::uint64_t{1} << (off % word_bits));
    }
}

}

Search::Search(const World& world, const SearchSetup& setup, int net, bool guarded)
    : world_(world), setup_(setup), net_(net), board_(world.board()) {
    const Net& net_entry = board_.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board_.rules.classes[net_entry.net_class];
    const Nm base_track = std::max(fab_track_floor(board_, entry), !setup.sense.empty() && !board_.rules.classes.empty()
                              ? std::min(entry.track, board_.rules.classes.front().track)
                              : std::max({entry.track, net_entry.min_track, setup.min_track}));
    const Nm narrow_track = std::max({neck_floor_for(board_, setup_, net_, std::numeric_limits<Nm>::max()), net_entry.min_track, setup.min_track});
    fab_half_ = (fab_track_floor(board_, entry) + 1) / 2;
    half_ = (base_track + 1) / 2;
    if (setup.narrowest && setup.sense.empty() && is_wide_power_net(board_, setup_, net_)) {
        const Nm outer_need = (setup.amps > 0.0 && !board_.rules.layers.empty())
                                  ? width_for(setup.amps, board_.rules.layers.front().copper, false)
                                  : Nm{0};
        const Nm eff_half = (std::max(narrow_track, outer_need) + 1) / 2;
        if (eff_half < half_) half_ = eff_half;
    }
    needs_.assign(board_.rules.layers.size(), 0);
    halves_.assign(board_.rules.layers.size(), half_);
    layer_halves_.assign(board_.rules.layers.size(), std::max(half_, fab_half_));
    layer_loaded_floors_.assign(board_.rules.layers.size(), 0);
    neck_has_layer_.assign(board_.rules.layers.size(), 0);
    neck_layer_bounds_.assign(board_.rules.layers.size(), Box{});
    const Nm trunk_base = (setup.narrowest && is_wide_power_net(board_, setup_, net_)) ? std::min(base_track, narrow_track) : base_track;
    for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
        if (setup.amps > 0 && setup.sense.empty() && board_.routable(net, layer)) {
            needs_[layer] = width_for(setup.amps, board_.rules.layers[layer].copper, layer > 0 && layer + 1 < board_.rules.layers.size());
            layer_loaded_floors_[layer] = loaded_trunk_floor(layer);
            halves_[layer] = (std::max({trunk_base, needs_[layer], layer_loaded_floors_[layer]}) + 1) / 2;
        } else {
            layer_loaded_floors_[layer] = loaded_trunk_floor(layer);
        }
        layer_halves_[layer] = std::max(halves_[layer], fab_half_);
    }
    clearance_ = entry.clearance;
    narrow_reach_ = std::max<Nm>(0, setup.neck - static_cast<Nm>(std::ceil(static_cast<double>(setup.pitch) * std::sqrt(2.0))));
    init_gang(net_entry, entry);
    init_vip_pads(entry);
    for (const std::size_t id : setup.shun)
        if (world_.present(id)) shunned_.push_back(id);
    bound_ = board_.nets[static_cast<std::size_t>(net)].bound;
    net_on_plane_ = net_carries_plane(board_, net_);
    build_firm_bits(setup_.firm, setup_.soft_from, world_.size(), firm_bits_, firm_base_, firm_bit_len_);
    if (setup_.need_blockers) bump_gen(flat_arena.via_blocker_stamp, flat_arena.via_blocker_gen, world_.size());
    init_splits_and_costs(entry, guarded);
}

void Search::init_gang(const Net& net_entry, const NetClass& entry) {
    const ViaKind& kind = board_.rules.vias[entry.via];
    gang_via_half_ = kind.pad / 2;
    const bool bulk_gang = !setup_.allow_single_bulk_via && net_entry.bulk && setup_.sense.empty() &&
                           (setup_.amps >= constants::power_redundant_via_amps.value || setup_.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
    const std::size_t gang = std::max(setup_.amps > 0 ? vias_for(setup_.amps, kind.drill) : std::size_t{1},
                                      bulk_gang ? static_cast<std::size_t>(constants::bulk_rail_min_vias.value) : std::size_t{1});
    if (gang <= 1) return;
    const bool linear = gang <= static_cast<std::size_t>(linear_gang_max.value);
    const std::size_t columns = linear ? gang : static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang))));
    const std::size_t rows = linear ? std::size_t{1} : (gang + columns - 1) / columns;
    const double pitch = static_cast<double>(kind.drill + board_.rules.hole_spacing);
    Nm farthest = 0;
    for (std::size_t index = 0; index < gang; ++index) {
        const double across = (static_cast<double>(index % columns) - static_cast<double>(columns - 1) / 2) * pitch;
        const double down = (static_cast<double>(index / columns) - static_cast<double>(rows - 1) / 2) * pitch;
        gang_.push_back({static_cast<Nm>(std::llround(across)), static_cast<Nm>(std::llround(down))});
        farthest = std::max(farthest, static_cast<Nm>(std::ceil(std::hypot(across, down))));
    }
    if (columns != rows) {
        gang_alt_.reserve(gang_.size());
        for (const Point& offset : gang_) gang_alt_.push_back({offset.y, offset.x});
    }
    gang_reach_ = farthest + kind.pad / 2;
    gang_drill_ = 2 * farthest + kind.drill;
}

void Search::init_vip_pads(const NetClass& entry) {
    if (!board_.rules.pad_vias || !gang_.empty() || !setup_.sense.empty()) return;
    const ViaKind& vk = board_.rules.vias[entry.via];
    const Nm via_r = vk.pad / 2;
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    for (const Item& pad : board_.fixed) {
        if (pad.kind != ItemKind::pad || pad.net != net_ || pad.first != pad.last) continue;
        if (pad.first < vk.first || pad.first > vk.last) continue;
        const Box pb = pad.shape.bound();
        const Point centre{(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2};
        if (!contains_disc(pad.shape, centre, via_r + vip_inset)) continue;
        const Item check = via(board_, net_, centre);
        bool exists = false;
        world_.each_meeting(check, [&](std::size_t oid) {
            const Item& other = world_.item(oid);
            if (other.kind == ItemKind::via && other.net == net_ &&
                other.first <= check.first && other.last >= check.last &&
                other.shape.core[0] == centre) {
                exists = true;
                return false;
            }
            return true;
        }, net_);
        if (!exists) own_vip_pads_.push_back({centre, pad.shape, pb, pad.first});
    }
}

static std::size_t count_distinct_coords(std::vector<Nm>& vals, Nm tol) {
    if (vals.empty()) return 0;
    std::sort(vals.begin(), vals.end());
    std::size_t count = 1;
    Nm prev = vals.front();
    for (std::size_t i = 1; i < vals.size(); ++i)
        if (vals[i] - prev > tol) {
            prev = vals[i];
            ++count;
        }
    return count;
}

static const std::vector<Box>& cached_bga_boxes(const Board& board) {
    struct Cache {
        const Board* board = nullptr;
        const Item* fixed_ptr = nullptr;
        std::size_t fixed_size = 0;
        Box outline{};
        std::vector<Box> boxes;
    };
    thread_local Cache cache;
    if (cache.board == &board && cache.fixed_ptr == board.fixed.data() && cache.fixed_size == board.fixed.size() &&
        cache.outline.x0 == board.outline.x0 && cache.outline.y0 == board.outline.y0 &&
        cache.outline.x1 == board.outline.x1 && cache.outline.y1 == board.outline.y1)
        return cache.boxes;
    cache = {&board, board.fixed.data(), board.fixed.size(), board.outline, {}};
    std::unordered_map<std::string, std::vector<Point>> by_part;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.first != item.last || item.owner.empty()) continue;
        const std::size_t dot = item.owner.find('.');
        const Box pb = item.shape.bound();
        by_part[dot == std::string::npos ? item.owner : item.owner.substr(0, dot)].push_back({(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2});
    }
    const std::size_t min_pads = static_cast<std::size_t>(bga_escape_min_pads.value);
    const std::size_t min_axis = static_cast<std::size_t>(bga_escape_min_axis.value);
    const Nm tol = static_cast<Nm>(bga_escape_axis_tol_nm.value);
    const Nm margin = static_cast<Nm>(bga_escape_margin_nm.value);
    for (const auto& [part, pts] : by_part) {
        if (pts.size() < min_pads) continue;
        std::vector<Nm> xs, ys;
        xs.reserve(pts.size());
        ys.reserve(pts.size());
        Nm x0 = pts.front().x, x1 = x0, y0 = pts.front().y, y1 = y0;
        for (const Point p : pts) {
            xs.push_back(p.x);
            ys.push_back(p.y);
            x0 = std::min(x0, p.x);
            x1 = std::max(x1, p.x);
            y0 = std::min(y0, p.y);
            y1 = std::max(y1, p.y);
        }
        if (count_distinct_coords(xs, tol) >= min_axis && count_distinct_coords(ys, tol) >= min_axis)
            cache.boxes.push_back({x0 - margin, y0 - margin, x1 + margin, y1 + margin});
    }
    return cache.boxes;
}

void Search::init_dir_costs() {
    const std::size_t layer_count = board_.rules.layers.size();
    std::array<std::int64_t, directions> iso{};
    for (int h = 0; h < directions; ++h)
        iso[static_cast<std::size_t>(h)] = (h & 1) == 0 ? straight : diagonal;
    dir_step_cost_.assign(layer_count, iso);
    bga_iso_step_cost_ = iso;
    std::size_t inner_signal_layers = 0;
    for (std::size_t l = 0; l < layer_count; ++l)
        if (is_inner_signal(l)) ++inner_signal_layers;
    hv_active_ = inner_signal_layers >= static_cast<std::size_t>(hv_min_inner_signal_layers.value);
    inner_via_ = static_cast<Nm>(inner_nonbound_via_nm.value) * straight / setup_.pitch;
    if (!hv_active_) return;
    bga_boxes_ = cached_bga_boxes(board_);
    const std::int64_t diag_hv = static_cast<std::int64_t>(std::llround(static_cast<double>(diagonal) * hv_pref_diag_ratio.value));
    const std::int64_t wrong_hv = static_cast<std::int64_t>(std::llround(static_cast<double>(straight) * hv_wrong_way_ratio.value));
    const std::int64_t outer_straight = static_cast<std::int64_t>(std::llround(static_cast<double>(straight) * hv_outer_transit_ratio.value));
    const std::int64_t outer_diag = static_cast<std::int64_t>(std::llround(static_cast<double>(diagonal) * hv_outer_transit_ratio.value));
    for (int h = 0; h < directions; ++h)
        bga_iso_step_cost_[static_cast<std::size_t>(h)] = (h & 1) == 0 ? straight : diag_hv;
    const bool penalize_outer = inner_signal_layers >= static_cast<std::size_t>(hv_outer_min_inner_signal_layers.value);
    std::size_t inner_idx = 0;
    for (std::size_t l = 0; l < layer_count; ++l) {
        if (!is_inner_signal(l)) {
            if (penalize_outer && !setup_.surface && board_.rules.layers[l].kind == LayerKind::signal)
                for (int h = 0; h < directions; ++h)
                    dir_step_cost_[l][static_cast<std::size_t>(h)] = (h & 1) == 0 ? outer_straight : outer_diag;
            continue;
        }
        const bool prefer_h = (inner_idx++ % 2) == 0;
        for (int h = 0; h < directions; ++h) {
            if ((h & 1) != 0) dir_step_cost_[l][static_cast<std::size_t>(h)] = diag_hv;
            else dir_step_cost_[l][static_cast<std::size_t>(h)] = (((h & 2) == 0) == prefer_h) ? straight : wrong_hv;
        }
    }
}

void Search::allow_outer_transit() {
    for (std::size_t l = 0; l < dir_step_cost_.size(); ++l) {
        if (is_inner_signal(l)) continue;
        for (int h = 0; h < directions; ++h)
            dir_step_cost_[l][static_cast<std::size_t>(h)] = (h & 1) == 0 ? straight : diagonal;
    }
}

std::optional<Point> Search::vip_hub_for(std::size_t layer, Point at) const {
    if (own_vip_pads_.empty() || spine_half_ > 0 || !gang_.empty()) return std::nullopt;
    for (const OwnVipPad& entry : own_vip_pads_) {
        if (entry.layer != layer) continue;
        if (at.x < entry.bound.x0 || at.x > entry.bound.x1 || at.y < entry.bound.y0 || at.y > entry.bound.y1) continue;
        if (std::abs(at.x - entry.centre.x) > setup_.pitch || std::abs(at.y - entry.centre.y) > setup_.pitch) continue;
        if (touching(disc(at, 0), entry.shape)) return entry.centre;
    }
    return std::nullopt;
}

std::optional<Point> Search::vip_hub_at(const Cell& cell) const {
    if (own_vip_pads_.empty() || spine_half_ > 0 || !gang_.empty()) return std::nullopt;
    const Point at = point(cell);
    if (const std::optional<Point> on_layer = vip_hub_for(cell.layer, at)) return on_layer;
    for (const OwnVipPad& entry : own_vip_pads_) {
        if (at.x < entry.bound.x0 || at.x > entry.bound.x1 || at.y < entry.bound.y0 || at.y > entry.bound.y1) continue;
        if (std::abs(at.x - entry.centre.x) > setup_.pitch || std::abs(at.y - entry.centre.y) > setup_.pitch) continue;
        if (touching(disc(at, 0), entry.shape)) return entry.centre;
    }
    return std::nullopt;
}

Point Search::via_hub_for(const Cell& cell) const {
    if (const std::optional<Point> hub = vip_hub_at(cell)) return *hub;
    return point(cell);
}

bool Search::in_same_vip_pad(std::size_t layer, Point pt, Point hub) const {
    if (own_vip_pads_.empty() || spine_half_ > 0 || !gang_.empty()) return false;
    for (const OwnVipPad& entry : own_vip_pads_) {
        if (entry.layer == layer && entry.centre == hub && touching(disc(pt, 0), entry.shape)) return true;
    }
    return false;
}

bool Search::is_inner_signal(std::size_t layer) const {
    return layer > 0 && layer + 1 < board_.rules.layers.size() && board_.rules.layers[layer].kind == LayerKind::signal;
}

std::int64_t Search::via_cost_between(std::size_t from_layer, std::size_t to_layer) const {
    if (hv_active_ && !bound_ && spine_half_ == 0 && is_inner_signal(from_layer) && is_inner_signal(to_layer))
        return inner_via_;
    return via_;
}

std::int64_t Search::min_via_cost_from(std::size_t from_layer) const {
    if (hv_active_ && !bound_ && spine_half_ == 0 && is_inner_signal(from_layer)) return inner_via_;
    return via_;
}

void Search::init_splits_and_costs(const NetClass& entry, bool guarded) {
    layer_has_split_.assign(board_.rules.layers.size(), 0);
    bool any_routable_layer_has_split = false;
    for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
        const std::optional<std::size_t> ref = board_.reference_of(layer);
        if (ref && (!board_.rules.layers[*ref].regions.empty() || !board_.rules.layers[*ref].voids.empty())) {
            layer_has_split_[layer] = 1;
            if (board_.routable(net_, layer)) any_routable_layer_has_split = true;
        }
    }
    soft_split_active_ = !bound_ && !net_on_plane_ && setup_.sense.empty() && any_routable_layer_has_split;
    const Nm reach = half_ + entry.clearance;
    guarded_ = guarded;
    raw_sag_ = setup_.pitch * setup_.pitch / (4 * std::max<Nm>(reach, 1)) + 1;
    sag_ = 0;
    greed_ = static_cast<std::int64_t>(setup_.greed * static_cast<double>(greed_base));
    index_lanes();
    cross_ = static_cast<Nm>(constants::cross_length.value) * straight / setup_.pitch;
    ride_ = static_cast<Nm>(constants::ride_length.value) * straight / setup_.pitch;
    way_ = (setup_.guide == nullptr || (setup_.off_plane && net_on_plane_)) ? nullptr : setup_.guide->way_of(net_);
    turn_ = setup_.turn * straight / setup_.pitch;
    via_ = setup_.via * straight / setup_.pitch;
    single_via_rev_ = static_cast<std::int64_t>(std::llround(single_via_reversal_penalty.value)) * straight / setup_.pitch;
    pad_dam_toll_ = static_cast<Nm>(constants::pad_dam_toll.value) * straight / setup_.pitch;
    soft_split_cost_ = static_cast<Nm>(constants::soft_split_toll.value) * straight / setup_.pitch;
    xtalk_active_ = setup_.crosstalk && (world_.xtalk_flags(net_) != 0 || !setup_.sense.empty());
    const Nm width_now = 2 * half_;
    const Nm reach_cap = static_cast<Nm>(constants::xtalk_max_reach.value);
    xtalk_coplanar_ = std::min(reach_cap, half_ + static_cast<Nm>(std::llround(static_cast<double>(width_now) * constants::xtalk_coplanar_ratio.value)));
    xtalk_broadside_ = std::min(reach_cap, half_ + static_cast<Nm>(std::llround(static_cast<double>(width_now) * constants::xtalk_broadside_ratio.value)));
    init_dir_costs();
}

void Search::neck_at(const Item& pad) {
    const Box bound = pad.shape.bound();
    const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    const auto fits = [&](Nm width) {
        Item probe = own({ItemKind::track, net_, pad.first, pad.first, disc(centre, width / 2), 0, {}, 0});
        for (std::size_t layer = pad.first; layer <= pad.last; ++layer) {
            if (board_.rules.layers[layer].kind == LayerKind::plane) continue;
            probe.first = probe.last = layer;
            if (world_.clear_of(probe)) return true;
        }
        return false;
    };
    const Nm least = std::min(bound.x1 - bound.x0, bound.y1 - bound.y0);
    Nm neck_floor = neck_floor_for(board_, setup_, net_, least);
    if (is_wide_power_net(board_, setup_, net_) &&
        (setup_.amps >= constants::feed_anchor_amps.value ||
         setup_.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value))) {
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class];
        const Nm min_trunk = std::min(entry.track, static_cast<Nm>(bulk_loaded_min_track.value));
        neck_floor = std::max(neck_floor, std::min(least, min_trunk));
    }
    Nm narrow = std::max(board_.rules.least_track, neck_floor);
    if (!setup_.narrowest && !board_.rules.classes.empty() && least >= board_.rules.classes.front().track)
        narrow = std::max(narrow, board_.rules.classes.front().track);
    if (!setup_.narrowest && fits(2 * halves_[pad.first])) return;
    Nm wide = std::max(std::min(2 * halves_[pad.first], least), neck_floor);
    narrow = std::max(std::min(narrow, wide), neck_floor);
    if (setup_.narrowest) wide = narrow;
    if (wide >= 2 * halves_[pad.first] && fits(wide)) return;
    if (wide > narrow && !fits(wide)) {
        if (!fits(narrow)) wide = narrow;
        else {
            while (wide - narrow > neck_step) {
                const Nm middle = narrow + (wide - narrow) / 2;
                (fits(middle) ? narrow : wide) = middle;
            }
            wide = narrow;
        }
    }
    necks_.push_back({bound, (std::max(wide, narrow) + 1) / 2, least, pad.first, pad.last});
    const Box grown = layout::grown(bound, narrow_reach_);
    for (std::size_t layer = pad.first; layer <= pad.last && layer < neck_has_layer_.size(); ++layer) {
        if (!neck_has_layer_[layer]) {
            neck_has_layer_[layer] = 1;
            neck_layer_bounds_[layer] = grown;
        } else {
            neck_layer_bounds_[layer] = layout::united(neck_layer_bounds_[layer], grown);
        }
    }
}

Nm Search::loaded_trunk_floor(std::size_t layer) const {
    if (!is_wide_power_net(board_, setup_, net_) ||
        (setup_.amps < constants::feed_anchor_amps.value &&
         setup_.min_track < static_cast<Nm>(constants::bulk_rail_min_track.value)))
        return 0;
    const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class];
    return std::min(entry.track, std::max(needs_[layer], static_cast<Nm>(bulk_loaded_min_track.value)));
}

Nm Search::floor_at(std::size_t layer, Nm least) const {
    Nm base = std::max(board_.rules.least_track, neck_floor_for(board_, setup_, net_, least));
    if (!setup_.narrowest && !board_.rules.classes.empty() && least >= board_.rules.classes.front().track)
        base = std::max(base, board_.rules.classes.front().track);
    const Nm req = std::max({needs_[layer], board_.nets[static_cast<std::size_t>(net_)].min_track, loaded_trunk_floor(layer)});
    return (std::max(base, std::min(req, least)) + 1) / 2;
}

bool Search::shunned(const Item& probe) const {
    for (const std::size_t id : shunned_) {
        const Item& item = world_.item(id);
        const Nm gap = (item.net == net_ && !item.sense && setup_.sense.empty()) ? Nm{0} : clearance_;
        if (item.first <= probe.last && probe.first <= item.last && !apart(probe.shape, item.shape, gap)) return true;
    }
    return false;
}

void Search::index_lanes() {
    lanes_.clear();
    const std::size_t layer_count = board_.rules.layers.size();
    lane_has_layer_.assign(layer_count, 0);
    lane_bounds_.assign(layer_count, Box{});
    for (std::size_t index = 0; index < setup_.lanes.size(); ++index) {
        const Lane& lane = setup_.lanes[index];
        if (lane.net == net_ || (partner_ != no_net && lane.net == partner_) || left(lane)) continue;
        if (lane.layer < layer_count) {
            if (!lane_has_layer_[lane.layer]) {
                lane_has_layer_[lane.layer] = 1;
                lane_bounds_[lane.layer] = lane.box;
            } else {
                lane_bounds_[lane.layer] = layout::united(lane_bounds_[lane.layer], lane.box);
            }
        }
        const Nm extra = spine_half_ == 0 && halves_[lane.layer] > board_.rules.least_track / 2 ? halves_[lane.layer] - board_.rules.least_track / 2 : 0;
        const Box box = layout::grown(lane.box, extra);
        for (Nm column = box.x0 / lane_cell; column <= box.x1 / lane_cell; ++column)
            for (Nm row = box.y0 / lane_cell; row <= box.y1 / lane_cell; ++row) lanes_[cell_key({column, row, lane.layer})].push_back(index);
    }
}

Item Search::own(Item item) const {
    if (setup_.sense.empty()) return item;
    item.sense = true;
    item.owner = setup_.sense;
    return item;
}

bool Search::left(const Lane& lane) const {
    FlatArena& arena = flat_arena;
    const std::uint64_t uid = world_.uid();
    const std::size_t epoch = world_.state_epoch();
    if (arena.left_world_uid != uid || arena.left_state_epoch != epoch) {
        arena.left_map.clear();
        arena.left_world_uid = uid;
        arena.left_state_epoch = epoch;
    }
    const LeftLaneKey key{lane.stub, lane.layer, lane.mouth.x, lane.mouth.y, lane.net};
    const auto found = arena.left_map.find(key);
    if (found != arena.left_map.end()) return found->second;
    const Item probe{ItemKind::track, no_net, lane.layer, lane.layer, disc(lane.mouth, board_.rules.least_track / 2), 0, {}, 0};
    const bool hit = world_.has_conflict_matching(probe, [&](std::size_t id) {
        if (id == lane.stub) return false;
        const Item& other = world_.item(id);
        return other.net == lane.net && other.kind != ItemKind::pad;
    });
    arena.left_map.emplace(key, hit);
    return hit;
}

void Search::record_stub_endpoints(std::size_t sid, const Item& stub, const std::vector<Cell>& cells,
                                   const std::unordered_set<Key>& non_tip_cells, std::unordered_set<Key>& tip_keys) {
    const Nm max_reach = setup_.pitch + stub.shape.radius;
    const __int128 max_reach2 = static_cast<__int128>(max_reach) * max_reach;
    for (std::size_t end = 0; end < 2; ++end) {
        const Point tip = stub.shape.core[end];
        const Point other = stub.shape.core[1 - end];
        const bool free_tip = !endpoint_touches_other(world_, net_, sid, stub.first, tip);
        const Nm dx = tip.x - other.x;
        const Nm dy = tip.y - other.y;
        __int128 min_d2 = std::numeric_limits<__int128>::max();
        for (const Cell& cell : cells)
            if (cell.layer == stub.first) min_d2 = std::min(min_d2, dist2_pt(point(cell), tip));
        if (min_d2 > max_reach2) continue;
        for (const Cell& cell : cells) {
            if (cell.layer != stub.first || dist2_pt(point(cell), tip) != min_d2) continue;
            const Key key = cell_key(cell);
            tip_keys.insert(key);
            if (!free_tip || non_tip_cells.count(key) != 0 || cell_touches_other(world_, net_, sid, cell.layer, point(cell), true)) {
                stub_heading_at_[key].ambiguous = true;
                continue;
            }
            auto [it, fresh] = stub_heading_at_.try_emplace(key, StubDir{dx, dy, false, false});
            if (!fresh && !it->second.ambiguous) {
                const __int128 cross = static_cast<__int128>(it->second.dx) * dy - static_cast<__int128>(it->second.dy) * dx;
                const __int128 dot = static_cast<__int128>(it->second.dx) * dx + static_cast<__int128>(it->second.dy) * dy;
                if (it->second.interior || cross != 0 || dot <= 0) it->second.ambiguous = true;
            }
        }
    }
}

void Search::record_stub_interior(std::size_t sid, const Item& stub, const std::vector<Cell>& cells,
                                  const std::unordered_set<Key>& non_tip_cells, const std::unordered_set<Key>& tip_keys) {
    const Nm adx = stub.shape.core[1].x - stub.shape.core[0].x;
    const Nm ady = stub.shape.core[1].y - stub.shape.core[0].y;
    if (adx != 0 && ady != 0 && std::abs(adx) != std::abs(ady)) return;
    for (const Cell& cell : cells) {
        if (cell.layer != stub.first) continue;
        const Key key = cell_key(cell);
        if (tip_keys.count(key) != 0) continue;
        if (non_tip_cells.count(key) != 0 || cell_touches_other(world_, net_, sid, cell.layer, point(cell), true)) {
            stub_heading_at_[key].ambiguous = true;
            continue;
        }
        auto [it, fresh] = stub_heading_at_.try_emplace(key, StubDir{adx, ady, true, false});
        if (!fresh && !it->second.ambiguous) {
            const __int128 cross = static_cast<__int128>(it->second.dx) * ady - static_cast<__int128>(it->second.dy) * adx;
            if (!it->second.interior || cross != 0) it->second.ambiguous = true;
        }
    }
}

void Search::index_stubs(const std::vector<std::size_t>& sources) {
    stub_heading_at_.clear();
    std::unordered_set<Key> non_tip_cells;
    std::vector<std::size_t> track_ids;
    for (const std::size_t id : sources) {
        const Item& item = world_.item(id);
        if (item.kind == ItemKind::pad || item.kind == ItemKind::via) {
            for (const Cell& cell : cells_on(item)) non_tip_cells.insert(cell_key(cell));
        } else if (item.kind == ItemKind::track && item.shape.count >= 2 && item.shape.core[0] != item.shape.core[1] &&
                   board_.routable(net_, item.first)) {
            track_ids.push_back(id);
        }
    }
    if (track_ids.empty()) return;
    std::sort(track_ids.begin(), track_ids.end());
    track_ids.erase(std::unique(track_ids.begin(), track_ids.end()), track_ids.end());
    for (const std::size_t sid : track_ids) {
        const Item& stub = world_.item(sid);
        const std::vector<Cell> cells = cells_on(stub);
        if (cells.empty()) continue;
        std::unordered_set<Key> tip_keys;
        record_stub_endpoints(sid, stub, cells, non_tip_cells, tip_keys);
        record_stub_interior(sid, stub, cells, non_tip_cells, tip_keys);
    }
}

bool Search::stub_blocks_heading(const Cell& cell, int heading) const {
    if (stub_heading_at_.empty()) return false;
    const auto found = stub_heading_at_.find(cell_key(cell));
    if (found == stub_heading_at_.end() || found->second.ambiguous) return false;
    const __int128 sx = static_cast<__int128>(step_x[static_cast<std::size_t>(heading)]);
    const __int128 sy = static_cast<__int128>(step_y[static_cast<std::size_t>(heading)]);
    const __int128 dot = sx * found->second.dx + sy * found->second.dy;
    if (!found->second.interior) return dot < 0;
    const __int128 cross = sx * found->second.dy - sy * found->second.dx;
    return cross != 0 && dot != 0;
}

bool Search::in_sight(int net, Point from, Point to, std::size_t layer) const {
    return world_.clear_of(Item{ItemKind::track, net, layer, layer, capsule(from, to, pair_half_), 0, {}, 0});
}

bool Search::in_lane(const Item& drilled) const {
    if (lanes_.empty()) return false;
    const Nm keep = std::max(drilled.shape.radius,
                             drilled.drill > 0 ? drilled.drill / 2 + board_.rules.hole_clearance : Nm{0});
    const Shape guard = (drilled.shape.count == 1 && keep > drilled.shape.radius)
                            ? disc(drilled.shape.core[0], keep)
                            : drilled.shape;
    const Box bound = guard.bound();
    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
        if (layer >= lane_has_layer_.size() || !lane_has_layer_[layer]) continue;
        const Box& lb = lane_bounds_[layer];
        if (bound.x1 < lb.x0 || bound.x0 > lb.x1 || bound.y1 < lb.y0 || bound.y0 > lb.y1) continue;
        for (Nm column = bound.x0 / lane_cell; column <= bound.x1 / lane_cell; ++column)
            for (Nm row = bound.y0 / lane_cell; row <= bound.y1 / lane_cell; ++row) {
                const auto bucket = lanes_.find(cell_key({column, row, layer}));
                if (bucket == lanes_.end()) continue;
                for (const std::size_t index : bucket->second)
                    if (touching(guard, rectangle(setup_.lanes[index].box))) return true;
            }
    }
    return false;
}

void Search::toll_ends(Point from, Point to) {
    tolled_ends_ = true;
    end_from_ = from;
    end_to_ = to;
}

void Search::gate_headings(int start, int end, std::unordered_set<Key> starts, std::unordered_set<Key> ends) {
    start_heading_ = start;
    end_heading_ = end;
    gated_starts_ = std::move(starts);
    gated_ends_ = std::move(ends);
}

int Search::turned_at(const Cell& cell, int heading) const {
    return swing_ > 0 && length_of(point(cell), end_to_) <= static_cast<double>(swing_) ? heading + 1 : 0;
}

std::int64_t Search::end_toll(const Cell& cell, Point anchor) const {
    return tolled_ends_ ? 2 * static_cast<std::int64_t>(std::llround(length_of(point(cell), anchor))) * straight / setup_.pitch : 0;
}

void Search::orient(Point near_axis, Point far_axis) {
    oriented_ = true;
    near_axis_ = near_axis;
    far_axis_ = far_axis;
}

int Search::facing(int heading, Point axis) {
    const Nm value = static_cast<Nm>(step_x[static_cast<std::size_t>(heading)]) * axis.y -
                     static_cast<Nm>(step_y[static_cast<std::size_t>(heading)]) * axis.x;
    return value > 0 ? 1 : value < 0 ? -1 : 0;
}

void Search::as_spine(const PairShape& shape) {
    turn_ *= static_cast<std::int64_t>(constants::pair_turn.value);
    via_ = static_cast<std::int64_t>(std::llround(static_cast<double>(via_) * constants::pair_via_ratio.value));
    via_reversal_ = static_cast<std::int64_t>(std::llround(pair_via_reversal_penalty.value)) * straight / setup_.pitch;
    min_hop_cost_ = static_cast<Nm>(constants::pair_min_hop.value) * straight / setup_.pitch;
    partner_ = shape.partner;
    partner_on_plane_ = net_carries_plane(board_, partner_);
    spine_half_ = shape.half;
    sag_ = raw_sag_;
    spine_via_ = shape.via_half;
    spine_drill_ = shape.via_drill;
    spine_run_ = shape.via_run;
    const Nm pair_clear_gap = board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].clearance;
    least_run_ = (2 * shape.half + pair_clear_gap + setup_.pitch - 1) / setup_.pitch;
    pair_offset_ = shape.offset;
    pair_half_ = shape.track_half;
    pair_apart_ = shape.via_apart;
    pair_sag_ = setup_.pitch * setup_.pitch / (2 * std::max<Nm>(shape.track_half, 1)) + 1;
    pair_keep_ = via(board_, net_, Point{0, 0}).shape.radius + shape.track_half + pair_clear_gap + pair_sag_;
    const Nm reach_cap = static_cast<Nm>(constants::xtalk_max_reach.value);
    xtalk_coplanar_ = std::min(reach_cap, spine_half_ + static_cast<Nm>(std::llround(static_cast<double>(2 * shape.track_half) * constants::xtalk_coplanar_ratio.value)));
    xtalk_broadside_ = std::min(reach_cap, spine_half_ + static_cast<Nm>(std::llround(static_cast<double>(2 * shape.track_half) * constants::xtalk_broadside_ratio.value)));
    own_vip_pads_.clear();
    hv_active_ = false;
    std::array<std::int64_t, directions> iso{};
    for (int h = 0; h < directions; ++h)
        iso[static_cast<std::size_t>(h)] = (h & 1) == 0 ? straight : diagonal;
    dir_step_cost_.assign(board_.rules.layers.size(), iso);
    index_lanes();
}

Nm Search::half_at(const Cell& cell) const {
    if (spine_half_ > 0) return spine_half_;
    if (necks_.empty() || cell.layer >= neck_has_layer_.size() || !neck_has_layer_[cell.layer])
        return layer_halves_[cell.layer];
    const Point at = point(cell);
    const Box& nb = neck_layer_bounds_[cell.layer];
    if (at.x < nb.x0 || at.x > nb.x1 || at.y < nb.y0 || at.y > nb.y1) return layer_halves_[cell.layer];
    Nm half = halves_[cell.layer];
    const Nm loaded_floor = layer_loaded_floors_[cell.layer];
    const Nm loaded_half = (loaded_floor + 1) / 2;
    for (const Neck& neck : necks_) {
        if (cell.layer < neck.first || cell.layer > neck.last) continue;
        const Box& bound = neck.bound;
        const Nm dx = std::max<Nm>({bound.x0 - at.x, at.x - bound.x1, 0});
        const Nm dy = std::max<Nm>({bound.y0 - at.y, at.y - bound.y1, 0});
        if (dx * dx + dy * dy <= narrow_reach_ * narrow_reach_) {
            Nm nh = std::max(neck.half, floor_at(cell.layer, neck.least));
            if (loaded_half > 0) {
                if (dx > setup_.pitch || dy > setup_.pitch) nh = std::max(nh, loaded_half);
                else nh = std::max(nh, (std::min(neck.least, loaded_floor) + 1) / 2);
            }
            half = std::min(half, nh);
        }
    }
    return std::max(half, fab_half_);
}

bool Search::barred(const Cell& cell) const {
    const Nm half = half_at(cell);
    const Nm extra = spine_half_ == 0 && half > board_.rules.least_track / 2 ? half - board_.rules.least_track / 2 : 0;
    return barred_at(point(cell), cell.layer, extra);
}

bool Search::barred_at(Point at, std::size_t layer, Nm extra) const {
    if (lanes_.empty() || layer >= lane_has_layer_.size() || !lane_has_layer_[layer]) return false;
    const Box& lb = lane_bounds_[layer];
    if (at.x + extra < lb.x0 || at.x - extra > lb.x1 || at.y + extra < lb.y0 || at.y - extra > lb.y1) return false;
    const auto bucket = lanes_.find(cell_key({at.x / lane_cell, at.y / lane_cell, layer}));
    if (bucket == lanes_.end()) return false;
    for (const std::size_t index : bucket->second) {
        const Box& box = setup_.lanes[index].box;
        if (at.x + extra >= box.x0 && at.x - extra <= box.x1 && at.y + extra >= box.y0 && at.y - extra <= box.y1) return true;
    }
    return false;
}

std::vector<Cell> Search::cells_on(const Item& item) const {
    std::vector<Cell> cells;
    const Box bound = item.shape.bound();
    const auto low = [&](Nm value, Nm origin) { return (value - origin + setup_.pitch - 1) / setup_.pitch; };
    const auto high = [&](Nm value, Nm origin) { return (value - origin) / setup_.pitch; };
    Shape spine = item.shape;
    if (item.kind == ItemKind::track) spine.radius = std::min(spine.radius, setup_.pitch / 2);
    for (int pass = 0; pass < 2; ++pass) {
        const Shape& reach = pass == 0 ? spine : item.shape;
        const bool strict_pad = pass == 0 && item.kind == ItemKind::pad;
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            if (!board_.routable(net_, layer)) continue;
            for (std::int64_t column = low(bound.x0, board_.outline.x0); column <= high(bound.x1, board_.outline.x0); ++column)
                for (std::int64_t row = low(bound.y0, board_.outline.y0); row <= high(bound.y1, board_.outline.y0); ++row) {
                    const Cell cell{column, row, layer};
                    const Point at = point(cell);
                    if (strict_pad && (at.x <= bound.x0 || at.x >= bound.x1 || at.y <= bound.y0 || at.y >= bound.y1)) continue;
                    if (touching(reach, disc(at, 0))) cells.push_back(cell);
                }
        }
        if (!cells.empty()) break;
    }
    if (cells.empty()) {
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            if (!board_.routable(net_, layer)) continue;
            for (std::int64_t column = floor_div(bound.x0 - board_.outline.x0, setup_.pitch);
                 column <= floor_div(bound.x1 - board_.outline.x0, setup_.pitch) + 1; ++column)
                for (std::int64_t row = floor_div(bound.y0 - board_.outline.y0, setup_.pitch);
                     row <= floor_div(bound.y1 - board_.outline.y0, setup_.pitch) + 1; ++row) {
                    const Cell cell{column, row, layer};
                    if (!apart(item.shape, disc(point(cell), 0), half_at(cell) / 2)) cells.push_back(cell);
                }
        }
    }
    return cells;
}

void Search::set_window(const Box& window) {
    window_ = window;
    legal_.clear();
    drill_.clear();
    visits_.clear();
    soft_.clear();
    soft_drill_.clear();
    paired_.clear();
    drilled_.clear();
    cornered_.clear();
    under_.clear();
    xtalk_.clear();
    noted_.clear();
    deferred_via_blockers_.clear();
    deferred_pour_sites_.clear();
    if (setup_.need_blockers) bump_gen(flat_arena.via_blocker_stamp, flat_arena.via_blocker_gen, world_.size());
}

}
