#include "route_power_internal.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace schgen::route::power_detail {

PowerPlan Planner::settle(std::vector<int> owner, std::vector<std::vector<std::size_t>>& necks, std::optional<std::size_t> floor, bool strict, bool* screened,
                 const PowerPlan* base_plan, const std::vector<std::vector<std::size_t>>* base_necks, const JudgeCache* base_cache,
                 JudgeCache* cache_out) const {
    necks.assign(rails_.size(), {});
    if (solid_ > 1) {
        std::vector<char> kept(cells_, 0);
        for (std::int64_t row = 0; row + solid_ <= grid_.rows; ++row)
            for (std::int64_t column = 0; column + solid_ <= grid_.columns; ++column) {
                const int rail = owner[grid_.index(column, row)];
                if (rail == unowned) continue;
                bool whole = true;
                for (std::int64_t down = 0; down < solid_ && whole; ++down)
                    for (std::int64_t across = 0; across < solid_ && whole; ++across) whole = owner[grid_.index(column + across, row + down)] == rail;
                if (!whole) continue;
                for (std::int64_t down = 0; down < solid_; ++down)
                    for (std::int64_t across = 0; across < solid_; ++across) kept[grid_.index(column + across, row + down)] = 1;
            }
        for (std::size_t at = 0; at < cells_; ++at)
            if (!kept[at]) owner[at] = unowned;
    }
    std::vector<int> part(cells_, unowned);
    struct Piece {
        int rail = 0;
        std::size_t count = 0;
        std::int64_t first_row = 0, last_row = 0, first_column = 0, last_column = 0;
    };
    std::vector<Piece> pieces;
    for (std::size_t seed = 0; seed < cells_; ++seed) {
        if (owner[seed] == unowned || part[seed] != unowned) continue;
        const int id = static_cast<int>(pieces.size());
        pieces.push_back({owner[seed], 0, grid_.row_of(seed), grid_.row_of(seed), grid_.column_of(seed), grid_.column_of(seed)});
        std::deque<std::size_t> flood{seed};
        part[seed] = id;
        while (!flood.empty()) {
            const std::size_t at = flood.front();
            flood.pop_front();
            Piece& grown = pieces.back();
            ++grown.count;
            grown.first_row = std::min(grown.first_row, grid_.row_of(at));
            grown.last_row = std::max(grown.last_row, grid_.row_of(at));
            grown.first_column = std::min(grown.first_column, grid_.column_of(at));
            grown.last_column = std::max(grown.last_column, grid_.column_of(at));
            for (std::size_t side = 0; side < side_x.size(); ++side) {
                const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                if (!grid_.inside(column, row)) continue;
                const std::size_t next = grid_.index(column, row);
                if (owner[next] != owner[seed] || part[next] != unowned) continue;
                part[next] = id;
                flood.push_back(next);
            }
        }
    }
    for (std::size_t at = 0; at < cells_; ++at) {
        if (owner[at] == unowned) continue;
        const Rail& rail = rails_[static_cast<std::size_t>(owner[at])];
        if (rail.sought == 0 || part[at] != part[rail.root]) owner[at] = unowned;
    }
    PowerPlan plan;
    plan.layer = layer_;
    for (const Rail& rail : rails_) {
        RailReport report;
        report.net = rail.net;
        report.pins = rail.seats.size();
        report.current = rail.heaviest;
        const int self = static_cast<int>(&rail - rails_.data());
        for (const Seat& seat : rail.seats) {
            if (!seat.senses) report.stated += std::max(seat.amps, 0.0);
            if (seat.senses) report.sensing.push_back(seat.owner);
            else if (seat.seated && owner[seat.cell] == self) ++report.joined;
            else report.stranded.push_back(seat.owner);
        }
        plan.rails.push_back(std::move(report));
    }
    if (floor && screened != nullptr) {
        std::size_t joined = 0;
        for (const RailReport& report : plan.rails) joined += report.joined;
        if (strict ? joined <= *floor : joined < *floor) {
            *screened = true;
            return plan;
        }
    }
    const bool have_base = base_plan != nullptr && base_necks != nullptr && base_cache != nullptr && base_cache->settled_owner.size() == cells_;
    std::vector<char> diff_rails(rails_.size(), 1);
    std::map<int, const std::vector<Point>*> base_outlines;
    if (have_base) {
        diff_rails.assign(rails_.size(), 0);
        bool any_diff = false;
        for (std::size_t at = 0; at < cells_; ++at) {
            const int now = owner[at], was = base_cache->settled_owner[at];
            if (now == was) continue;
            any_diff = true;
            if (now != unowned) diff_rails[static_cast<std::size_t>(now)] = 1;
            if (was != unowned) diff_rails[static_cast<std::size_t>(was)] = 1;
        }
        if (!any_diff) {
            if (cache_out != nullptr) *cache_out = *base_cache;
            plan.regions = base_plan->regions;
            plan.rails = base_plan->rails;
            plan.drops = base_plan->drops;
            plan.voids = base_plan->voids;
            necks = *base_necks;
            return plan;
        }
        for (const Region& reg : base_plan->regions) base_outlines[reg.net] = &reg.outline;
    }
    std::vector<std::size_t> order(pieces.size());
    for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return pieces[a].count > pieces[b].count; });
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        const Piece& piece = pieces[order[rank]];
        const std::size_t rail_idx = static_cast<std::size_t>(piece.rail);
        const Rail& rail = rails_[rail_idx];
        if (rail.sought == 0 || part[rail.root] != static_cast<int>(order[rank])) continue;
        std::vector<Point> outline;
        if (have_base && !diff_rails[rail_idx]) {
            const auto found = base_outlines.find(rail.net);
            if (found != base_outlines.end()) outline = *found->second;
        } else {
            outline = outline_of(grid_, part, static_cast<int>(order[rank]), piece.first_row, piece.last_row, piece.first_column, piece.last_column);
        }
        if (outline.empty()) continue;
        Region region{rail.net, std::move(outline), static_cast<int>(rank) + 1, rules_.clearance, rules_.least};
        append_sense_voids(rail, region.outline, owner, plan.voids);
        RailReport& report = plan.rails[rail_idx];
        ++report.regions;
        report.area += static_cast<double>(piece.count) * static_cast<double>(grid_.cell) * static_cast<double>(grid_.cell);
        plan.regions.push_back(std::move(region));
    }
    if (cache_out != nullptr) cache_out->settled_owner = owner;
    if (have_base && carrying_ && !base_cache->guard_ran && base_cache->called_drop.size() == loads_.size() && base_cache->phase_a_drops.size() == loads_.size() &&
        base_cache->pre_guard_failed.size() == rails_.size()) {
        if (judge_incremental(plan, owner, necks, diff_rails, *base_plan, *base_necks, *base_cache, cache_out)) return plan;
    }
    judge(plan, owner, necks, cache_out);
    return plan;
}

void Planner::append_sense_voids(const Rail& rail, const std::vector<Point>& outline, const std::vector<int>& owner, std::vector<Box>& voids) const {
    if (rail.sensed.empty() || outline.empty()) return;
    const bool has_senses = std::any_of(rail.seats.begin(), rail.seats.end(), [](const Seat& seat) { return seat.senses; });
    if (!has_senses) return;
    const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(rail.net)].net_class];
    const Nm clear = board_.rules.vias[entry.via].pad + entry.clearance + std::max(entry.clearance, static_cast<Nm>(constants::mask_dam_gap.value)) + grid_.cell;
    for (const Item& item : board_.fixed) {
        if (item.kind != ItemKind::pad || item.net != rail.net || board_.taps.count(item.owner) == 0) continue;
        const Box bound = item.shape.bound();
        const std::int64_t c0 = std::max<std::int64_t>(0, (bound.x0 - clear - grid_.origin.x) / grid_.cell);
        const std::int64_t c1 = std::min<std::int64_t>(grid_.columns - 1, (bound.x1 + clear - grid_.origin.x) / grid_.cell);
        const std::int64_t r0 = std::max<std::int64_t>(0, (bound.y0 - clear - grid_.origin.y) / grid_.cell);
        const std::int64_t r1 = std::min<std::int64_t>(grid_.rows - 1, (bound.y1 + clear - grid_.origin.y) / grid_.cell);
        if (c0 > c1 || r0 > r1) continue;
        const Point pad_centre = centre_of(item);
        bool has_seed = false;
        std::int64_t sc = 0, sr = 0;
        double best_dist = std::numeric_limits<double>::max();
        for (std::int64_t r = r0; r <= r1; ++r)
            for (std::int64_t c = c0; c <= c1; ++c) {
                const std::size_t at = grid_.index(c, r);
                if (owner[at] != unowned || rail.sensed[at] == 0) continue;
                const Point pt = grid_.centre(c, r);
                if (!inside_outline(outline, pt)) continue;
                const double d = length_of(pt, pad_centre);
                if (!has_seed || d < best_dist) {
                    has_seed = true;
                    best_dist = d;
                    sc = c;
                    sr = r;
                }
            }
        if (!has_seed) continue;
        const std::int64_t span_c = c1 - c0 + 1;
        const std::int64_t span_r = r1 - r0 + 1;
        std::vector<char> visited(static_cast<std::size_t>(span_c * span_r), 0);
        const auto visit_idx = [&](std::int64_t c, std::int64_t r) -> std::size_t {
            return static_cast<std::size_t>((r - r0) * span_c + (c - c0));
        };
        std::deque<std::pair<std::int64_t, std::int64_t>> queue;
        visited[visit_idx(sc, sr)] = 1;
        queue.emplace_back(sc, sr);
        std::int64_t vc0 = sc, vc1 = sc, vr0 = sr, vr1 = sr;
        while (!queue.empty()) {
            const auto [cc, cr] = queue.front();
            queue.pop_front();
            vc0 = std::min(vc0, cc);
            vc1 = std::max(vc1, cc);
            vr0 = std::min(vr0, cr);
            vr1 = std::max(vr1, cr);
            for (std::size_t side = 0; side < side_x.size(); ++side) {
                const std::int64_t nc = cc + side_x[side], nr = cr + side_y[side];
                if (nc < c0 || nc > c1 || nr < r0 || nr > r1) continue;
                const std::size_t v_idx = visit_idx(nc, nr);
                if (visited[v_idx]) continue;
                const std::size_t at = grid_.index(nc, nr);
                if (owner[at] != unowned || rail.sensed[at] == 0) continue;
                if (!inside_outline(outline, grid_.centre(nc, nr))) continue;
                visited[v_idx] = 1;
                queue.emplace_back(nc, nr);
            }
        }
        for (;;) {
            std::int64_t bad_c = -1, bad_r = -1;
            for (std::int64_t r = vr0; r <= vr1 && bad_c < 0; ++r)
                for (std::int64_t c = vc0; c <= vc1; ++c)
                    if (owner[grid_.index(c, r)] != unowned) {
                        bad_c = c;
                        bad_r = r;
                        break;
                    }
            if (bad_c < 0) break;
            std::int64_t best_area = -1;
            std::int64_t next_c0 = vc0, next_c1 = vc1, next_r0 = vr0, next_r1 = vr1;
            const auto try_trim = [&](std::int64_t nc0, std::int64_t nc1, std::int64_t nr0, std::int64_t nr1) {
                if (nc0 > sc || nc1 < sc || nr0 > sr || nr1 < sr) return;
                const std::int64_t area = (nc1 - nc0 + 1) * (nr1 - nr0 + 1);
                if (area > best_area) {
                    best_area = area;
                    next_c0 = nc0;
                    next_c1 = nc1;
                    next_r0 = nr0;
                    next_r1 = nr1;
                }
            };
            if (bad_c < sc) try_trim(bad_c + 1, vc1, vr0, vr1);
            if (bad_c > sc) try_trim(vc0, bad_c - 1, vr0, vr1);
            if (bad_r < sr) try_trim(vc0, vc1, bad_r + 1, vr1);
            if (bad_r > sr) try_trim(vc0, vc1, vr0, bad_r - 1);
            if (best_area < 0) break;
            vc0 = next_c0;
            vc1 = next_c1;
            vr0 = next_r0;
            vr1 = next_r1;
        }
        const Point p0 = grid_.corner(vc0, vr0);
        const Point p1 = grid_.corner(vc1 + 1, vr1 + 1);
        const Box void_box{
            std::max(board_.outline.x0, p0.x),
            std::max(board_.outline.y0, p0.y),
            std::min(board_.outline.x1, p1.x),
            std::min(board_.outline.y1, p1.y),
        };
        if (void_box.x1 > void_box.x0 && void_box.y1 > void_box.y0 &&
            std::find(voids.begin(), voids.end(), void_box) == voids.end()) {
            voids.push_back(void_box);
        }
    }
}

bool Planner::judge_incremental(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, const std::vector<char>& diff_rails, const PowerPlan& base_plan,
                       const std::vector<std::vector<std::size_t>>& base_necks, const JudgeCache& base_cache, JudgeCache* cache_out) const {
    const Layer& base = board_.rules.layers[layer_];
    if (base.copper <= 0 || plan.voids != base_plan.voids) return false;
    std::vector<std::optional<Box>> region_bounds(rails_.size());
    for (const Region& reg : plan.regions) {
        if (reg.outline.empty()) continue;
        const auto found = rail_of_.find(reg.net);
        if (found == rail_of_.end()) continue;
        Box b{reg.outline.front().x, reg.outline.front().y, reg.outline.front().x, reg.outline.front().y};
        for (const Point pt : reg.outline) b = layout::united(b, Box{pt.x, pt.y, pt.x, pt.y});
        region_bounds[found->second] = region_bounds[found->second] ? layout::united(*region_bounds[found->second], b) : b;
    }
    const auto drop_bound = [&](const PinDrop& d) {
        const Nm rad = std::max(d.width, via_kind(d.net).pad) / 2;
        const Nm stub_rad = (d.pad_stub_width > 0 ? d.pad_stub_width : d.width) / 2;
        const Point seed = !d.vias.empty() ? d.vias.front() : (!d.path.empty() ? d.path.front() : d.from);
        Box b{seed.x - rad, seed.y - rad, seed.x + rad, seed.y + rad};
        for (const Point pt : d.vias) b = layout::united(b, Box{pt.x - rad, pt.y - rad, pt.x + rad, pt.y + rad});
        for (const Point pt : d.path) b = layout::united(b, Box{pt.x - rad, pt.y - rad, pt.x + rad, pt.y + rad});
        for (const auto& [pa, pb] : d.pad_stubs) {
            b = layout::united(b, Box{pa.x - stub_rad, pa.y - stub_rad, pa.x + stub_rad, pa.y + stub_rad});
            b = layout::united(b, Box{pb.x - stub_rad, pb.y - stub_rad, pb.x + stub_rad, pb.y + stub_rad});
        }
        return b;
    };
    std::vector<std::pair<std::size_t, Box>> base_drop_boxes;
    base_drop_boxes.reserve(base_plan.drops.size());
    for (const PinDrop& d : base_plan.drops) {
        const auto found = rail_of_.find(d.net);
        if (found != rail_of_.end()) base_drop_boxes.emplace_back(found->second, drop_bound(d));
    }
    const Nm carve_pad = rules_.clearance + rules_.least + grid_.cell;
    const Nm reach_pad = site_.reach + 2 * grid_.cell + gap_bound_;
    const auto touches_rail = [&](const Box& dbox, std::size_t u) {
        if (region_bounds[u] && layout::overlaps(Box{dbox.x0 - carve_pad, dbox.y0 - carve_pad, dbox.x1 + carve_pad, dbox.y1 + carve_pad}, *region_bounds[u])) return true;
        const Box rbox{dbox.x0 - reach_pad, dbox.y0 - reach_pad, dbox.x1 + reach_pad, dbox.y1 + reach_pad};
        for (std::size_t idx = 0; idx < loads_.size(); ++idx) {
            if (!base_cache.called_drop[idx]) continue;
            const auto found = rail_of_.find(loads_[idx].net);
            if (found == rail_of_.end() || found->second != u) continue;
            for (const Item* pad : loads_[idx].pads)
                if (layout::overlaps(rbox, pad->shape.bound())) return true;
        }
        const Box gbox{dbox.x0 - gap_bound_, dbox.y0 - gap_bound_, dbox.x1 + gap_bound_, dbox.y1 + gap_bound_};
        for (const auto& [owner_rail, ubox] : base_drop_boxes)
            if (owner_rail == u && layout::overlaps(gbox, ubox)) return true;
        return false;
    };
    std::vector<char> eval_rails = diff_rails;
    std::deque<std::size_t> queue;
    for (std::size_t r = 0; r < rails_.size(); ++r)
        if (eval_rails[r]) queue.push_back(r);
    while (!queue.empty()) {
        const std::size_t e = queue.front();
        queue.pop_front();
        for (const auto& [owner_rail, dbox] : base_drop_boxes) {
            if (owner_rail != e) continue;
            for (std::size_t u = 0; u < rails_.size(); ++u)
                if (!eval_rails[u] && touches_rail(dbox, u)) {
                    eval_rails[u] = 1;
                    queue.push_back(u);
                }
        }
    }
    const auto is_eval_net = [&](int net) {
        const auto found = rail_of_.find(net);
        return found != rail_of_.end() && eval_rails[found->second] != 0;
    };
    std::vector<Region> sub_regions;
    std::optional<Box> sub_box;
    for (const Region& reg : plan.regions) {
        if (!is_eval_net(reg.net)) continue;
        sub_regions.push_back(reg);
        const std::size_t r = rail_of_.at(reg.net);
        if (region_bounds[r]) sub_box = sub_box ? layout::united(*sub_box, *region_bounds[r]) : region_bounds[r];
    }
    if (sub_regions.empty() || sub_regions.size() >= plan.regions.size() || !sub_box) return false;
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    const Nm align = 2 * plane_step;
    const bool aligned = align > 0 && align % static_cast<Nm>(constants::island_cell.value) == 0 && align % static_cast<Nm>(constants::current_cell.value) == 0;
    Box sub_outline = board_.outline;
    if (aligned) {
        const Nm margin = 2 * rules_.least + 2 * rules_.clearance + 2 * align;
        const Nm kx0 = std::max<Nm>(0, (sub_box->x0 - margin - board_.outline.x0) / align);
        const Nm ky0 = std::max<Nm>(0, (sub_box->y0 - margin - board_.outline.y0) / align);
        const Nm kx1 = (std::max<Nm>(0, sub_box->x1 + margin - board_.outline.x0) + align - 1) / align;
        const Nm ky1 = (std::max<Nm>(0, sub_box->y1 + margin - board_.outline.y0) + align - 1) / align;
        sub_outline.x0 = std::min(board_.outline.x1, board_.outline.x0 + kx0 * align);
        sub_outline.y0 = std::min(board_.outline.y1, board_.outline.y0 + ky0 * align);
        sub_outline.x1 = std::min(board_.outline.x1, std::max(sub_outline.x0, board_.outline.x0 + kx1 * align));
        sub_outline.y1 = std::min(board_.outline.y1, std::max(sub_outline.y0, board_.outline.y0 + ky1 * align));
    }
    const Nm drill_pad = rules_.clearance + rules_.least;
    const Box drill_box{sub_outline.x0 - drill_pad, sub_outline.y0 - drill_pad, sub_outline.x1 + drill_pad, sub_outline.y1 + drill_pad};
    std::vector<const Item*> sub_drilled;
    sub_drilled.reserve(site_.drilled.size());
    for (const Item* item : site_.drilled)
        if (item->first <= layer_ && layer_ <= item->last && layout::overlaps(item->shape.bound(), drill_box)) sub_drilled.push_back(item);
    Board probe = board_;
    probe.outline = sub_outline;
    Layer& on = probe.rules.layers[layer_];
    on.kind = LayerKind::plane;
    on.regions = std::move(sub_regions);
    on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
    on.plane_net = on.regions.front().net;
    const PlaneGrid grid(on, probe.outline);
    const Islands islands(probe, layer_, sub_drilled);
    std::deque<Item> made;
    std::vector<PourLoad> loads;
    loads.reserve(loads_.size());
    std::vector<PourFinding> findings;
    std::vector<std::pair<std::size_t, std::vector<Spot>>> entries;
    std::vector<char> landed(loads_.size(), 0);
    std::vector<char> anchor_orphan(loads_.size(), 0);
    std::vector<double> magnitude(loads_.size(), 0);
    std::map<int, std::size_t> feed_loads, draw_loads;
    std::map<int, double> total_feed_amps, total_draw_amps;
    std::map<int, bool> direct_feed, direct_draw;
    const double anchor_floor = constants::feed_anchor_amps.value;
    const Nm anchor_reach = static_cast<Nm>(constants::feed_drop_reach.value);
    for (const PourLoad& load : loads_) {
        if (!is_eval_net(load.net)) continue;
        if (load.amps >= anchor_floor) {
            ++feed_loads[load.net];
            total_feed_amps[load.net] += load.amps;
        } else if (-load.amps >= anchor_floor) {
            ++draw_loads[load.net];
            total_draw_amps[load.net] += -load.amps;
        }
    }
    std::vector<char> called_drop = base_cache.called_drop;
    std::vector<std::optional<PinDrop>> phase_a_drops = base_cache.phase_a_drops;
    for (std::size_t idx = 0; idx < loads_.size(); ++idx)
        if (is_eval_net(loads_[idx].net)) {
            called_drop[idx] = 0;
            phase_a_drops[idx] = std::nullopt;
        }
    std::vector<PinDrop> chosen;
    std::vector<PinDrop> new_eval_drops;
    const auto planted_at = [&](PourLoad& load, const PinDrop& drop) {
        load.drills.clear();
        for (const Point at : drop.vias) {
            made.push_back(via(board_, load.net, at));
            load.drills.push_back(&made.back());
        }
    };
    for (std::size_t index = 0; index < loads_.size(); ++index) {
        if (!is_eval_net(loads_[index].net)) {
            if (base_cache.phase_a_drops[index]) chosen.push_back(*base_cache.phase_a_drops[index]);
            loads.push_back(loads_[index]);
            continue;
        }
        PourLoad load = loads_[index];
        magnitude[index] = std::abs(load.amps);
        const bool planted = std::any_of(load.drills.begin(), load.drills.end(), [&](const Item* item) {
            return item->first <= layer_ && layer_ <= item->last && on.net_at(centre_of(*item), &grid) == load.net;
        });
        landed[index] = planted;
        if (planted && load.amps >= anchor_floor) direct_feed[load.net] = true;
        if (planted && -load.amps >= anchor_floor) direct_draw[load.net] = true;
        if (!planted && !site_.dropped_pins.empty()) {
            std::set<std::string> seen_pins;
            std::vector<Point> reused_vias;
            bool reused_lands = false;
            const auto check_dropped = [&](const std::string& pin) {
                if (!seen_pins.insert(pin).second) return;
                const auto found = site_.dropped_pins.find(pin);
                if (found == site_.dropped_pins.end()) return;
                for (const Point at : found->second) {
                    reused_vias.push_back(at);
                    if (on.net_at(at, &grid) == load.net) reused_lands = true;
                }
            };
            for (const std::string& pin : load.pins) check_dropped(pin);
            for (const Item* pad : load.pads) check_dropped(pad->owner);
            if (reused_lands) {
                load.drills.clear();
                for (const Point at : reused_vias) {
                    made.push_back(via(board_, load.net, at));
                    load.drills.push_back(&made.back());
                }
                landed[index] = 1;
                if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                loads.push_back(std::move(load));
                continue;
            }
        }
        if (!planted) {
            const Nm margin = landing_margin(load.net);
            std::vector<Spot> legal;
            for (const Spot& spot : landings_[index])
                if (on.holds(load.net, spot.first, margin, &grid)) legal.push_back(spot);
            const bool near = !legal.empty();
            const bool needs_wide = load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least;
            const bool heavy = needs_wide && vias_for(std::abs(load.amps), via_kind(load.net).drill) > 1;
            const bool sole_anchor = needs_wide && std::abs(load.amps) >= anchor_floor &&
                                     ((load.amps > 0 && feed_loads[load.net] == 1) || (load.amps < 0 && draw_loads[load.net] == 1));
            if (near && load.amps >= anchor_floor) direct_feed[load.net] = true;
            if (near && -load.amps >= anchor_floor) direct_draw[load.net] = true;
            if (!near && heavy) {
                called_drop[index] = 1;
                if (std::optional<PinDrop> drop = cached_drop_for(index, load, owner, on, grid, islands, chosen, made)) {
                    phase_a_drops[index] = *drop;
                    new_eval_drops.push_back(*drop);
                    planted_at(load, *drop);
                    chosen.push_back(std::move(*drop));
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    loads.push_back(std::move(load));
                    continue;
                }
            }
            if (!near && !heavy) {
                const Nm cap = needs_wide && std::abs(load.amps) >= anchor_floor ? anchor_reach : Nm{0};
                legal = far_spots(load, static_cast<int>(rail_of_.at(load.net)), owner, on, grid, cap);
            }
            if (!near && (heavy || (sole_anchor && legal.empty()))) {
                anchor_orphan[index] = 1;
                PourFinding finding;
                finding.net = load.net;
                finding.measured = false;
                finding.amps = std::abs(load.amps);
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
                std::string pins;
                for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                const Nm tried_reach = std::abs(load.amps) >= anchor_floor
                                           ? std::max({site_.reach, needs_of(load.net, finding.amps), anchor_reach})
                                           : std::max(site_.reach, needs_of(load.net, finding.amps));
                finding.text = base.name + ": " + pins + " carry " + std::to_string(finding.amps) + " A, which needs " + std::to_string(vias_for(finding.amps, via_kind(load.net).drill)) +
                               " vias into their pour, and none can land within " + std::to_string(layout::to_mm(tried_reach)) +
                               " mm of them, so the router would take that current along a track to a place the plan cannot foresee";
                findings.push_back(std::move(finding));
            }
            if (!legal.empty()) {
                landed[index] = 1;
                if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                Nm nearest = legal.front().second;
                for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
                for (const Spot& spot : legal) {
                    if (near && spot.second > nearest + via_kind(load.net).pad) continue;
                    made.push_back(via(board_, load.net, spot.first));
                    load.drills.push_back(&made.back());
                }
                if (load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least) entries.emplace_back(index, std::move(legal));
            }
        }
        loads.push_back(std::move(load));
    }
    for (const auto& entry : feed_loads) {
        const int net = entry.first;
        const std::size_t count = entry.second;
        if (count == 0 || direct_feed[net]) continue;
        const double fed_amps = total_feed_amps[net];
        if (needs_of(net, fed_amps) <= rules_.least) continue;
        const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
        if (already) continue;
        PourFinding finding;
        finding.net = net;
        finding.measured = false;
        finding.amps = fed_amps;
        for (const PourLoad& load : loads_)
            if (load.net == net && load.amps >= anchor_floor)
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
        finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(fed_amps) +
                       " A of feed current with no feed pin over its pour or joined by a planned drop, so its copper was not measured";
        findings.push_back(std::move(finding));
    }
    for (const auto& entry : draw_loads) {
        const int net = entry.first;
        const std::size_t count = entry.second;
        if (count == 0 || direct_draw[net]) continue;
        const double drawn_amps = total_draw_amps[net];
        if (needs_of(net, drawn_amps) <= rules_.least) continue;
        const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
        if (already) continue;
        PourFinding finding;
        finding.net = net;
        finding.measured = false;
        finding.amps = drawn_amps;
        for (const PourLoad& load : loads_)
            if (load.net == net && -load.amps >= anchor_floor)
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
        finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(drawn_amps) +
                       " A of load current with no load pin over its pour or joined by a planned drop, so its copper was not measured";
        findings.push_back(std::move(finding));
    }
    for (std::size_t index = 0; index < loads.size(); ++index) {
        if (!is_eval_net(loads[index].net) || landed[index] || anchor_orphan[index] || loads[index].amps == 0) continue;
        std::optional<std::size_t> onto;
        Nm best = 0;
        for (std::size_t other = 0; other < loads.size(); ++other) {
            if (!landed[other] || loads[other].net != loads[index].net) continue;
            for (const Item* mine : loads[index].pads)
                for (const Item* theirs : loads[other].pads) {
                    const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                    if (onto && away >= best) continue;
                    onto = other;
                    best = away;
                }
        }
        if (!onto) continue;
        PourLoad& target = loads[*onto];
        target.amps += loads[index].amps;
        magnitude[*onto] += magnitude[index];
        target.pins.insert(target.pins.end(), loads[index].pins.begin(), loads[index].pins.end());
        if (std::abs(target.amps) <= magnitude[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
        loads[index].amps = 0;
    }
    for (auto& [index, envelope] : entries)
        if (loads[index].amps == 0 || needs_of(loads[index].net, std::abs(loads[index].amps)) <= rules_.least) envelope.clear();
    std::map<std::size_t, PourFinding> failing;
    for (const auto& [index, envelope] : entries) {
        if (envelope.empty()) continue;
        const PourLoad& load = loads[index];
        double opposite = 0;
        std::vector<const Item*> far;
        for (const PourLoad& other : loads) {
            if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
            opposite += std::abs(other.amps);
            for (const Item* item : other.drills)
                if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
        }
        if (opposite == 0) continue;
        const double amps = std::min(std::abs(load.amps), opposite);
        const Nm needs = needs_of(load.net, amps);
        if (needs <= rules_.least) continue;
        const ViaKind& kind = via_kind(load.net);
        const std::size_t count = vias_for(std::abs(load.amps), kind.drill);
        const Nm pitch = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2;
        std::vector<Spot> ordered = envelope;
        std::stable_sort(ordered.begin(), ordered.end(), [](const Spot& a, const Spot& b) {
            return a.second != b.second ? a.second < b.second : a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x;
        });
        const Nm nearest = ordered.front().second;
        std::vector<Point> starts;
        const std::size_t start_limit = static_cast<std::size_t>(constants::judge_starts.value);
        for (const Spot& spot : ordered)
            if (starts.size() < start_limit && spot.second <= nearest + kind.pad &&
                std::all_of(starts.begin(), starts.end(), [&](Point start) { return spacing(start, spot.first) >= 2 * kind.pad; }))
                starts.push_back(spot.first);
        if (starts.empty() && !ordered.empty()) starts.push_back(ordered.front().first);
        std::optional<PourFinding> worst;
        for (const Point start : starts) {
            std::vector<Point> cluster{start};
            while (cluster.size() < count) {
                std::optional<Point> next;
                std::pair<Nm, Nm> best{0, 0};
                for (const Spot& spot : ordered) {
                    if (spacing(start, spot.first) > static_cast<Nm>(count) * pitch || std::any_of(cluster.begin(), cluster.end(), [&](Point taken) { return spacing(taken, spot.first) < pitch; })) continue;
                    const std::pair<Nm, Nm> rank{(spot.second - nearest) / pitch, spacing(start, spot.first)};
                    if (next && rank >= best) continue;
                    next = spot.first;
                    best = rank;
                }
                if (!next) break;
                cluster.push_back(*next);
            }
            std::vector<const Item*> from;
            Box hull{start.x, start.y, start.x, start.y};
            for (const Point at : cluster) {
                made.push_back(via(board_, load.net, at));
                from.push_back(&made.back());
                hull = layout::united(hull, Box{at.x, at.y, at.x, at.y});
            }
            PourFinding finding;
            finding.net = load.net;
            finding.amps = amps;
            finding.needs = needs;
            const std::vector<std::size_t> under = islands.under(*from.front());
            if (under.empty()) finding.neck.push_back(start);
            else {
                const Nm out = kind.pad / 2 + depth;
                const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
                std::vector<const Item*> to = far;
                for (std::size_t side = 0; side < std::size(corners); ++side) {
                    made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                    to.push_back(&made.back());
                }
                const Nm margin = static_cast<Nm>(constants::current_cell.value);
                const Box window{hull.x0 - out - margin, hull.y0 - out - margin, hull.x1 + out + margin, hull.y1 + out + margin};
                finding.has = islands.width_between(under.front(), from, to, needs, &finding.neck, &window);
            }
            if (finding.has >= needs || (worst && needs - finding.has <= worst->needs - worst->has)) continue;
            std::string pins;
            for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
            finding.text = base.name + ": " + std::to_string(amps) + " A from " + pins + " through " + std::to_string(cluster.size()) + " vias at " + std::to_string(layout::to_mm(start.x)) + "," +
                           std::to_string(layout::to_mm(start.y)) + ", where its vias can land, crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide within " +
                           std::to_string(layout::to_mm(depth)) + " mm of them where " + std::to_string(layout::to_mm(needs)) + " mm is needed";
            worst = std::move(finding);
        }
        if (worst) failing.emplace(index, std::move(*worst));
    }
    struct PhaseBTask {
        std::size_t load_index = 0;
        double abs_amps = 0.0;
        const PinDrop* cached = nullptr;
    };
    std::vector<PhaseBTask> tasks;
    for (const auto& entry : failing) tasks.push_back({entry.first, std::abs(loads[entry.first].amps), nullptr});
    for (const PhaseBDrop& entry : base_cache.phase_b_drops)
        if (!is_eval_net(loads_[entry.load_index].net)) tasks.push_back({entry.load_index, entry.abs_amps, &entry.drop});
    std::sort(tasks.begin(), tasks.end(), [](const PhaseBTask& a, const PhaseBTask& b) {
        return a.abs_amps != b.abs_amps ? a.abs_amps > b.abs_amps : a.load_index < b.load_index;
    });
    std::vector<PhaseBDrop> phase_b_drops;
    for (const PhaseBTask& task : tasks) {
        if (task.cached != nullptr) {
            phase_b_drops.push_back({task.load_index, task.abs_amps, *task.cached});
            chosen.push_back(*task.cached);
            continue;
        }
        called_drop[task.load_index] = 1;
        if (std::optional<PinDrop> drop = cached_drop_for(task.load_index, loads[task.load_index], owner, on, grid, islands, chosen, made);
            drop && drop->needs - drop->has < failing.at(task.load_index).needs - failing.at(task.load_index).has) {
            phase_b_drops.push_back({task.load_index, task.abs_amps, *drop});
            new_eval_drops.push_back(*drop);
            planted_at(loads[task.load_index], *drop);
            chosen.push_back(std::move(*drop));
            failing.erase(task.load_index);
        }
    }
    for (const PinDrop& d : new_eval_drops) {
        const Box dbox = drop_bound(d);
        for (std::size_t u = 0; u < rails_.size(); ++u)
            if (!eval_rails[u] && touches_rail(dbox, u)) return false;
    }
    for (auto& entry : failing) findings.push_back(std::move(entry.second));
    std::optional<Islands> carved;
    if (!chosen.empty()) {
        const std::size_t before = probe.fixed.size();
        for (Item& item : drop_items(board_, chosen)) probe.fixed.push_back(std::move(item));
        std::vector<const Item*> extra;
        for (std::size_t at = before; at < probe.fixed.size(); ++at)
            if (probe.fixed[at].kind == ItemKind::via && layout::overlaps(probe.fixed[at].shape.bound(), drill_box)) extra.push_back(&probe.fixed[at]);
        if (!extra.empty()) carved = islands.carved_with(probe, layer_, extra);
    }
    const Islands& active_islands = carved ? *carved : islands;
    std::vector<PourLoad> eval_loads;
    for (const PourLoad& load : loads)
        if (is_eval_net(load.net)) eval_loads.push_back(load);
    for (PourFinding& finding : judge_pours(probe, layer_, active_islands, eval_loads, shares_)) findings.push_back(std::move(finding));
    if (findings.empty() && variant_.relief) {
        bool all_untouched_ok = true;
        for (std::size_t u = 0; u < rails_.size(); ++u)
            if (!eval_rails[u] && base_cache.pre_guard_failed[u]) {
                all_untouched_ok = false;
                break;
            }
        if (all_untouched_ok) return false;
    }
    plan.drops = std::move(chosen);
    for (std::size_t u = 0; u < rails_.size(); ++u)
        if (!eval_rails[u]) {
            plan.rails[u] = base_plan.rails[u];
            necks[u] = base_necks[u];
        } else {
            necks[u].clear();
        }
    for (const auto& [net, rail_idx] : rail_of_) {
        if (!eval_rails[rail_idx]) continue;
        double fed_on = 0.0, drawn_on = 0.0;
        for (std::size_t idx = 0; idx < loads.size(); ++idx) {
            if (!landed[idx] || loads[idx].net != net || loads[idx].amps == 0) continue;
            if (loads[idx].amps > 0) fed_on += loads[idx].amps;
            else drawn_on += -loads[idx].amps;
        }
        const double flowed = std::min(fed_on, drawn_on);
        if (flowed > plan.rails[rail_idx].current) plan.rails[rail_idx].current = flowed;
    }
    for (const PourFinding& finding : findings) {
        const auto found = rail_of_.find(finding.net);
        if (found == rail_of_.end() || !eval_rails[found->second]) continue;
        RailReport& report = plan.rails[found->second];
        report.findings.push_back(finding.text);
        const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, needs_of(finding.net, finding.amps)), has = finding.measured ? finding.has : 0;
        if (needs - has <= report.needed - report.corridor) continue;
        report.needed = needs;
        report.corridor = has;
        std::vector<std::size_t>& neck = necks[found->second];
        neck.clear();
        Nm column_sum = 0, row_sum = 0;
        for (const Point at : finding.neck) {
            column_sum += at.x;
            row_sum += at.y;
            const std::int64_t column = (at.x - grid_.origin.x) / grid_.cell, row = (at.y - grid_.origin.y) / grid_.cell;
            if (grid_.inside(column, row)) neck.push_back(grid_.index(column, row));
        }
        if (!finding.neck.empty()) report.weakest = {column_sum / static_cast<Nm>(finding.neck.size()), row_sum / static_cast<Nm>(finding.neck.size())};
    }
    if (cache_out != nullptr) {
        cache_out->called_drop = std::move(called_drop);
        cache_out->phase_a_drops = std::move(phase_a_drops);
        cache_out->phase_b_drops = std::move(phase_b_drops);
        cache_out->pre_guard_failed = base_cache.pre_guard_failed;
        for (std::size_t r = 0; r < rails_.size(); ++r)
            if (eval_rails[r]) cache_out->pre_guard_failed[r] = !plan.rails[r].findings.empty();
        cache_out->guard_ran = false;
    }
    return true;
}

void Planner::judge(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, JudgeCache* cache_out) const {
    if (!carrying_) {
        if (cache_out != nullptr) {
            cache_out->called_drop.assign(loads_.size(), 0);
            cache_out->phase_a_drops.assign(loads_.size(), std::nullopt);
            cache_out->phase_b_drops.clear();
            cache_out->pre_guard_failed.assign(rails_.size(), 0);
            cache_out->guard_ran = false;
        }
        return;
    }
    const Layer& base = board_.rules.layers[layer_];
    if (base.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + base.name + ", so its pours cannot be sized");
    if (cache_out != nullptr) {
        cache_out->called_drop.assign(loads_.size(), 0);
        cache_out->phase_a_drops.assign(loads_.size(), std::nullopt);
        cache_out->phase_b_drops.clear();
        cache_out->pre_guard_failed.assign(rails_.size(), 0);
        cache_out->guard_ran = false;
    }
    Board probe = board_;
    Layer& on = probe.rules.layers[layer_];
    on.kind = LayerKind::plane;
    on.regions = plan.regions;
    on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
    on.plane_net = plan.regions.empty() ? no_net : plan.regions.front().net;
    const PlaneGrid grid(on, probe.outline);
    const Islands islands(probe, layer_, site_.drilled);
    std::deque<Item> made;
    std::vector<PourLoad> loads;
    std::vector<PourFinding> findings;
    std::vector<std::pair<std::size_t, std::vector<Spot>>> entries;
    std::vector<char> landed(loads_.size(), 0);
    std::vector<char> anchor_orphan(loads_.size(), 0);
    std::vector<double> magnitude(loads_.size(), 0);
    std::map<int, std::size_t> feed_loads, draw_loads;
    std::map<int, double> total_feed_amps, total_draw_amps;
    std::map<int, bool> direct_feed, direct_draw;
    const double anchor_floor = constants::feed_anchor_amps.value;
    const Nm anchor_reach = static_cast<Nm>(constants::feed_drop_reach.value);
    for (const PourLoad& load : loads_) {
        if (load.amps >= anchor_floor) {
            ++feed_loads[load.net];
            total_feed_amps[load.net] += load.amps;
        } else if (-load.amps >= anchor_floor) {
            ++draw_loads[load.net];
            total_draw_amps[load.net] += -load.amps;
        }
    }
    std::vector<PinDrop> chosen;
    const auto planted_at = [&](PourLoad& load, const PinDrop& drop) {
        load.drills.clear();
        for (const Point at : drop.vias) {
            made.push_back(via(board_, load.net, at));
            load.drills.push_back(&made.back());
        }
    };
    for (std::size_t index = 0; index < loads_.size(); ++index) {
        PourLoad load = loads_[index];
        magnitude[index] = std::abs(load.amps);
        const bool planted = std::any_of(load.drills.begin(), load.drills.end(), [&](const Item* item) {
            return item->first <= layer_ && layer_ <= item->last && on.net_at(centre_of(*item), &grid) == load.net;
        });
        landed[index] = planted;
        if (planted && load.amps >= anchor_floor) direct_feed[load.net] = true;
        if (planted && -load.amps >= anchor_floor) direct_draw[load.net] = true;
        if (!planted && !site_.dropped_pins.empty()) {
            std::set<std::string> seen_pins;
            std::vector<Point> reused_vias;
            bool reused_lands = false;
            const auto check_dropped = [&](const std::string& pin) {
                if (!seen_pins.insert(pin).second) return;
                const auto found = site_.dropped_pins.find(pin);
                if (found == site_.dropped_pins.end()) return;
                for (const Point at : found->second) {
                    reused_vias.push_back(at);
                    if (on.net_at(at, &grid) == load.net) reused_lands = true;
                }
            };
            for (const std::string& pin : load.pins) check_dropped(pin);
            for (const Item* pad : load.pads) check_dropped(pad->owner);
            if (reused_lands) {
                load.drills.clear();
                for (const Point at : reused_vias) {
                    made.push_back(via(board_, load.net, at));
                    load.drills.push_back(&made.back());
                }
                landed[index] = 1;
                if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                loads.push_back(std::move(load));
                continue;
            }
        }
        if (!planted) {
            const Nm margin = landing_margin(load.net);
            std::vector<Spot> legal;
            for (const Spot& spot : landings_[index])
                if (on.holds(load.net, spot.first, margin, &grid)) legal.push_back(spot);
            const bool near = !legal.empty();
            const bool needs_wide = load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least;
            const bool heavy = needs_wide && vias_for(std::abs(load.amps), via_kind(load.net).drill) > 1;
            const bool sole_anchor = needs_wide && std::abs(load.amps) >= anchor_floor &&
                                     ((load.amps > 0 && feed_loads[load.net] == 1) || (load.amps < 0 && draw_loads[load.net] == 1));
            if (near && load.amps >= anchor_floor) direct_feed[load.net] = true;
            if (near && -load.amps >= anchor_floor) direct_draw[load.net] = true;
            if (!near && heavy) {
                if (cache_out != nullptr) cache_out->called_drop[index] = 1;
                if (std::optional<PinDrop> drop = cached_drop_for(index, load, owner, on, grid, islands, chosen, made)) {
                    if (cache_out != nullptr) cache_out->phase_a_drops[index] = *drop;
                    planted_at(load, *drop);
                    chosen.push_back(std::move(*drop));
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    loads.push_back(std::move(load));
                    continue;
                }
            }
            if (!near && !heavy) {
                const Nm cap = needs_wide && std::abs(load.amps) >= anchor_floor ? anchor_reach : Nm{0};
                legal = far_spots(load, static_cast<int>(rail_of_.at(load.net)), owner, on, grid, cap);
            }
            if (!near && (heavy || (sole_anchor && legal.empty()))) {
                anchor_orphan[index] = 1;
                PourFinding finding;
                finding.net = load.net;
                finding.measured = false;
                finding.amps = std::abs(load.amps);
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
                std::string pins;
                for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                const Nm tried_reach = std::abs(load.amps) >= anchor_floor
                                           ? std::max({site_.reach, needs_of(load.net, finding.amps), anchor_reach})
                                           : std::max(site_.reach, needs_of(load.net, finding.amps));
                finding.text = base.name + ": " + pins + " carry " + std::to_string(finding.amps) + " A, which needs " + std::to_string(vias_for(finding.amps, via_kind(load.net).drill)) +
                               " vias into their pour, and none can land within " + std::to_string(layout::to_mm(tried_reach)) +
                               " mm of them, so the router would take that current along a track to a place the plan cannot foresee";
                findings.push_back(std::move(finding));
            }
            if (!legal.empty()) {
                landed[index] = 1;
                if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                Nm nearest = legal.front().second;
                for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
                for (const Spot& spot : legal) {
                    if (near && spot.second > nearest + via_kind(load.net).pad) continue;
                    made.push_back(via(board_, load.net, spot.first));
                    load.drills.push_back(&made.back());
                }
                if (load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least) entries.emplace_back(index, std::move(legal));
            }
        }
        loads.push_back(std::move(load));
    }
    for (const auto& entry : feed_loads) {
        const int net = entry.first;
        const std::size_t count = entry.second;
        if (count == 0 || direct_feed[net]) continue;
        const double fed_amps = total_feed_amps[net];
        if (needs_of(net, fed_amps) <= rules_.least) continue;
        const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
        if (already) continue;
        PourFinding finding;
        finding.net = net;
        finding.measured = false;
        finding.amps = fed_amps;
        for (const PourLoad& load : loads_)
            if (load.net == net && load.amps >= anchor_floor)
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
        finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(fed_amps) +
                       " A of feed current with no feed pin over its pour or joined by a planned drop, so its copper was not measured";
        findings.push_back(std::move(finding));
    }
    for (const auto& entry : draw_loads) {
        const int net = entry.first;
        const std::size_t count = entry.second;
        if (count == 0 || direct_draw[net]) continue;
        const double drawn_amps = total_draw_amps[net];
        if (needs_of(net, drawn_amps) <= rules_.least) continue;
        const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
        if (already) continue;
        PourFinding finding;
        finding.net = net;
        finding.measured = false;
        finding.amps = drawn_amps;
        for (const PourLoad& load : loads_)
            if (load.net == net && -load.amps >= anchor_floor)
                for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
        finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(drawn_amps) +
                       " A of load current with no load pin over its pour or joined by a planned drop, so its copper was not measured";
        findings.push_back(std::move(finding));
    }
    for (std::size_t index = 0; index < loads.size(); ++index) {
        if (landed[index] || anchor_orphan[index] || loads[index].amps == 0) continue;
        std::optional<std::size_t> onto;
        Nm best = 0;
        for (std::size_t other = 0; other < loads.size(); ++other) {
            if (!landed[other] || loads[other].net != loads[index].net) continue;
            for (const Item* mine : loads[index].pads)
                for (const Item* theirs : loads[other].pads) {
                    const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                    if (onto && away >= best) continue;
                    onto = other;
                    best = away;
                }
        }
        if (!onto) continue;
        PourLoad& target = loads[*onto];
        target.amps += loads[index].amps;
        magnitude[*onto] += magnitude[index];
        target.pins.insert(target.pins.end(), loads[index].pins.begin(), loads[index].pins.end());
        if (std::abs(target.amps) <= magnitude[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
        loads[index].amps = 0;
    }
    for (auto& [index, envelope] : entries)
        if (loads[index].amps == 0 || needs_of(loads[index].net, std::abs(loads[index].amps)) <= rules_.least) envelope.clear();
    std::map<std::size_t, PourFinding> failing;
    for (const auto& [index, envelope] : entries) {
        if (envelope.empty()) continue;
        const PourLoad& load = loads[index];
        double opposite = 0;
        std::vector<const Item*> far;
        for (const PourLoad& other : loads) {
            if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
            opposite += std::abs(other.amps);
            for (const Item* item : other.drills)
                if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
        }
        if (opposite == 0) continue;
        const double amps = std::min(std::abs(load.amps), opposite);
        const Nm needs = needs_of(load.net, amps);
        if (needs <= rules_.least) continue;
        const ViaKind& kind = via_kind(load.net);
        const std::size_t count = vias_for(std::abs(load.amps), kind.drill);
        const Nm pitch = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2;
        std::vector<Spot> ordered = envelope;
        std::stable_sort(ordered.begin(), ordered.end(), [](const Spot& a, const Spot& b) {
            return a.second != b.second ? a.second < b.second : a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x;
        });
        const Nm nearest = ordered.front().second;
        std::vector<Point> starts;
        const std::size_t start_limit = static_cast<std::size_t>(constants::judge_starts.value);
        for (const Spot& spot : ordered)
            if (starts.size() < start_limit && spot.second <= nearest + kind.pad &&
                std::all_of(starts.begin(), starts.end(), [&](Point start) { return spacing(start, spot.first) >= 2 * kind.pad; }))
                starts.push_back(spot.first);
        if (starts.empty() && !ordered.empty()) starts.push_back(ordered.front().first);
        std::optional<PourFinding> worst;
        for (const Point start : starts) {
            std::vector<Point> cluster{start};
            while (cluster.size() < count) {
                std::optional<Point> next;
                std::pair<Nm, Nm> best{0, 0};
                for (const Spot& spot : ordered) {
                    if (spacing(start, spot.first) > static_cast<Nm>(count) * pitch || std::any_of(cluster.begin(), cluster.end(), [&](Point taken) { return spacing(taken, spot.first) < pitch; })) continue;
                    const std::pair<Nm, Nm> rank{(spot.second - nearest) / pitch, spacing(start, spot.first)};
                    if (next && rank >= best) continue;
                    next = spot.first;
                    best = rank;
                }
                if (!next) break;
                cluster.push_back(*next);
            }
            std::vector<const Item*> from;
            Box hull{start.x, start.y, start.x, start.y};
            for (const Point at : cluster) {
                made.push_back(via(board_, load.net, at));
                from.push_back(&made.back());
                hull = layout::united(hull, Box{at.x, at.y, at.x, at.y});
            }
            PourFinding finding;
            finding.net = load.net;
            finding.amps = amps;
            finding.needs = needs;
            const std::vector<std::size_t> under = islands.under(*from.front());
            if (under.empty()) finding.neck.push_back(start);
            else {
                const Nm out = kind.pad / 2 + depth;
                const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
                std::vector<const Item*> to = far;
                for (std::size_t side = 0; side < std::size(corners); ++side) {
                    made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                    to.push_back(&made.back());
                }
                const Nm margin = static_cast<Nm>(constants::current_cell.value);
                const Box window{hull.x0 - out - margin, hull.y0 - out - margin, hull.x1 + out + margin, hull.y1 + out + margin};
                finding.has = islands.width_between(under.front(), from, to, needs, &finding.neck, &window);
            }
            if (finding.has >= needs || (worst && needs - finding.has <= worst->needs - worst->has)) continue;
            std::string pins;
            for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
            finding.text = base.name + ": " + std::to_string(amps) + " A from " + pins + " through " + std::to_string(cluster.size()) + " vias at " + std::to_string(layout::to_mm(start.x)) + "," +
                           std::to_string(layout::to_mm(start.y)) + ", where its vias can land, crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide within " +
                           std::to_string(layout::to_mm(depth)) + " mm of them where " + std::to_string(layout::to_mm(needs)) + " mm is needed";
            worst = std::move(finding);
        }
        if (worst) failing.emplace(index, std::move(*worst));
    }
    std::vector<std::size_t> short_entries;
    for (const auto& entry : failing) short_entries.push_back(entry.first);
    std::stable_sort(short_entries.begin(), short_entries.end(), [&](std::size_t one, std::size_t other) { return std::abs(loads[one].amps) > std::abs(loads[other].amps); });
    for (const std::size_t index : short_entries) {
        if (cache_out != nullptr) cache_out->called_drop[index] = 1;
        if (std::optional<PinDrop> drop = cached_drop_for(index, loads[index], owner, on, grid, islands, chosen, made); drop && drop->needs - drop->has < failing.at(index).needs - failing.at(index).has) {
            if (cache_out != nullptr) cache_out->phase_b_drops.push_back({index, std::abs(loads[index].amps), *drop});
            planted_at(loads[index], *drop);
            chosen.push_back(std::move(*drop));
            failing.erase(index);
        }
    }
    for (auto& entry : failing) findings.push_back(std::move(entry.second));
    std::optional<Islands> carved;
    if (!chosen.empty()) {
        const std::size_t before = probe.fixed.size();
        for (Item& item : drop_items(board_, chosen)) probe.fixed.push_back(std::move(item));
        std::vector<const Item*> extra;
        for (std::size_t at = before; at < probe.fixed.size(); ++at)
            if (probe.fixed[at].kind == ItemKind::via) extra.push_back(&probe.fixed[at]);
        carved = islands.carved_with(probe, layer_, extra);
    }
    plan.drops = chosen;
    for (const auto& [net, rail_idx] : rail_of_) {
        double fed_on = 0.0, drawn_on = 0.0;
        for (std::size_t idx = 0; idx < loads.size(); ++idx) {
            if (!landed[idx] || loads[idx].net != net || loads[idx].amps == 0) continue;
            if (loads[idx].amps > 0) fed_on += loads[idx].amps;
            else drawn_on += -loads[idx].amps;
        }
        const double flowed = std::min(fed_on, drawn_on);
        if (flowed > plan.rails[rail_idx].current) plan.rails[rail_idx].current = flowed;
    }
    const Islands& active_islands = carved ? *carved : islands;
    for (PourFinding& finding : judge_pours(probe, layer_, active_islands, loads, shares_)) findings.push_back(std::move(finding));
    if (cache_out != nullptr) {
        for (const PourFinding& finding : findings) {
            const auto found = rail_of_.find(finding.net);
            if (found != rail_of_.end()) cache_out->pre_guard_failed[found->second] = 1;
        }
    }
    if (findings.empty() && variant_.relief) {
        if (cache_out != nullptr) cache_out->guard_ran = true;
        const World weighed_world(probe);
        const PourGuard weighed(weighed_world, {layer_}, false, {{layer_, &active_islands}}, shares_);
        for (const PourShortfall& gap : weighed.shortfalls(0)) {
            PourFinding finding;
            finding.net = gap.net;
            finding.needs = gap.needs;
            finding.has = gap.has;
            finding.neck = gap.neck;
            finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(gap.net)].name + " brings each pin its share of the current through copper " +
                           std::to_string(layout::to_mm(gap.has)) + " mm wide where " + std::to_string(layout::to_mm(gap.needs)) +
                           " mm is needed, as the router's guard of the pour measures it";
            findings.push_back(std::move(finding));
        }
    }
    for (const PourFinding& finding : findings) {
        const auto found = rail_of_.find(finding.net);
        if (found == rail_of_.end()) continue;
        RailReport& report = plan.rails[found->second];
        report.findings.push_back(finding.text);
        const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, needs_of(finding.net, finding.amps)), has = finding.measured ? finding.has : 0;
        if (needs - has <= report.needed - report.corridor) continue;
        report.needed = needs;
        report.corridor = has;
        std::vector<std::size_t>& neck = necks[found->second];
        neck.clear();
        Nm column_sum = 0, row_sum = 0;
        for (const Point at : finding.neck) {
            column_sum += at.x;
            row_sum += at.y;
            const std::int64_t column = (at.x - grid_.origin.x) / grid_.cell, row = (at.y - grid_.origin.y) / grid_.cell;
            if (grid_.inside(column, row)) neck.push_back(grid_.index(column, row));
        }
        if (!finding.neck.empty()) report.weakest = {column_sum / static_cast<Nm>(finding.neck.size()), row_sum / static_cast<Nm>(finding.neck.size())};
    }
}

}

