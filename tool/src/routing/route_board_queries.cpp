#include "route_board_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route {
namespace {

void exterior_of_box(const Shape& shape, const Box& box, std::vector<Shape>& out) {
    if (shape.count == 0) return;
    if (shape.count == 1) {
        if (!board_detail::point_in_box(shape.core[0], box)) out.push_back(shape);
        return;
    }
    if (shape.count > 2) {
        out.push_back(shape);
        return;
    }
    const Point p0 = shape.core[0], p1 = shape.core[1];
    const double dx = static_cast<double>(p1.x - p0.x), dy = static_cast<double>(p1.y - p0.y);
    double t0 = 0.0, t1 = 1.0;
    const auto clip = [&](double p, double q) {
        if (p == 0.0) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    if (!clip(-dx, static_cast<double>(p0.x - box.x0)) || !clip(dx, static_cast<double>(box.x1 - p0.x)) ||
        !clip(-dy, static_cast<double>(p0.y - box.y0)) || !clip(dy, static_cast<double>(box.y1 - p0.y))) {
        out.push_back(shape);
        return;
    }
    if (t0 > 0.0) {
        const Point q0{p0.x + static_cast<Nm>(std::llround(t0 * dx)), p0.y + static_cast<Nm>(std::llround(t0 * dy))};
        out.push_back(capsule(p0, q0, shape.radius));
    }
    if (t1 < 1.0) {
        const Point q1{p0.x + static_cast<Nm>(std::llround(t1 * dx)), p0.y + static_cast<Nm>(std::llround(t1 * dy))};
        out.push_back(capsule(q1, p1, shape.radius));
    }
}

bool drill_clashes_exterior(const Board& board, const Item& drilled, const Item& against, const Box& box,
                            const std::vector<Shape>& ext) {
    if (drilled.drill <= 0) return false;
    const Point c = drill_center(drilled);
    if (board_detail::point_in_box(c, box)) return false;
    const Shape hole = disc(c, drilled.drill / 2);
    for (const Shape& s : ext) {
        if (against.guard > 0 && !apart(drilled.shape, s, against.guard)) return true;
        if (!apart(hole, s, board.rules.hole_clearance)) return true;
    }
    return false;
}

std::optional<bool> tap_clipped_clash(const Board& board, const std::vector<Item>& items,
                                      const std::unordered_map<std::string, std::vector<std::size_t>>& tap_pads,
                                      const Item& candidate, const Item& other) {
    if (candidate.net == no_net || candidate.net != other.net || candidate.sense == other.sense) return std::nullopt;
    const Item& sensing = candidate.sense ? candidate : other;
    const Item& met = candidate.sense ? other : candidate;
    if (sensing.kind == ItemKind::pad || met.kind == ItemKind::pad) return std::nullopt;
    const auto it = tap_pads.find(sensing.owner);
    if (it == tap_pads.end()) return std::nullopt;
    for (const std::size_t tid : it->second) {
        const Item& tap = items[tid];
        if (tap.net != sensing.net) continue;
        if (tap.first > sensing.last || sensing.first > tap.last || tap.first > met.last || met.first > tap.last) continue;
        const bool s_hits = touching(sensing.shape, tap.shape);
        const bool m_hits = touching(met.shape, tap.shape);
        if (!s_hits && !m_hits) continue;
        if (!(s_hits && m_hits) && touching(candidate.shape, other.shape)) return true;
        const Box box = tap.shape.bound();
        std::vector<Shape> ext_a, ext_b;
        if (candidate.sense ? s_hits : m_hits) exterior_of_box(candidate.shape, box, ext_a);
        else ext_a.push_back(candidate.shape);
        if (other.sense ? s_hits : m_hits) exterior_of_box(other.shape, box, ext_b);
        else ext_b.push_back(other.shape);
        if (ext_a.empty() || ext_b.empty()) return false;
        const Nm gap = board.rules.between(candidate, other, board.nets);
        for (const Shape& sa : ext_a)
            for (const Shape& sb : ext_b)
                if (!apart(sa, sb, gap)) return true;
        return drill_clashes_exterior(board, candidate, other, box, ext_b) ||
               drill_clashes_exterior(board, other, candidate, box, ext_a);
    }
    return std::nullopt;
}

std::uint8_t xtalk_axis_bit(Point a, Point b) {
    const Nm dx = b.x - a.x, dy = b.y - a.y;
    const Nm ax = std::abs(dx), ay = std::abs(dy);
    if (ax == 0 && ay == 0) return 0;
    if (ay * 2 < ax) return std::uint8_t{1};
    if (ax * 2 < ay) return static_cast<std::uint8_t>(std::uint8_t{1} << 2);
    return (dx > 0) == (dy > 0) ? static_cast<std::uint8_t>(std::uint8_t{1} << 1)
                                 : static_cast<std::uint8_t>(std::uint8_t{1} << (1 + 2));
}

bool box_apart_by(const Box& a, const Box& b, Nm need) {
    return need >= 0 && (a.x1 + need <= b.x0 || b.x1 + need <= a.x0 || a.y1 + need <= b.y0 || b.y1 + need <= a.y0);
}

bool boxes_disjoint(const Box& a, const Box& b) {
    return a.x1 < b.x0 || b.x1 < a.x0 || a.y1 < b.y0 || b.y1 < a.y0;
}

bool discs_closer(Point p, Point q, Nm reach) {
    if (reach <= 0) return false;
    const Nm dx = q.x - p.x;
    const Nm dy = q.y - p.y;
    if (dx >= reach || -dx >= reach || dy >= reach || -dy >= reach) return false;
    return static_cast<__int128>(dx) * static_cast<__int128>(dx) +
               static_cast<__int128>(dy) * static_cast<__int128>(dy) <
           static_cast<__int128>(reach) * static_cast<__int128>(reach);
}

bool drill_clashes_shape(const Item& drilled, const Item& other, const Box& other_bound, Nm hole_cl) {
    if (drilled.drill <= 0) return false;
    const Point c = drill_center(drilled);
    const Nm reach = drilled.drill / 2 + hole_cl;
    if (c.x + reach <= other_bound.x0 || other_bound.x1 + reach <= c.x ||
        c.y + reach <= other_bound.y0 || other_bound.y1 + reach <= c.y)
        return false;
    if (other.shape.count == 1)
        return discs_closer(c, other.shape.core[0], reach + other.shape.radius);
    return !apart(disc(c, drilled.drill / 2), other.shape, hole_cl);
}

}

bool World::kept_apart(const Item& candidate, const Item& other) const {
    if (!candidate.sense && !other.sense) return false;
    if (candidate.sense && other.sense) return candidate.owner != other.owner;
    const Item& sensing = candidate.sense ? candidate : other;
    const Item& met = candidate.sense ? other : candidate;
    if (met.kind != ItemKind::pad) return true;
    if (met.owner == sensing.owner) return false;
    const auto tap = board_.taps.find(sensing.owner);
    return tap == board_.taps.end() || tap->second != met.owner;
}

bool World::clash_with_bound(const Item& candidate, const Box& cand_bound, const Item& other, const Box& other_bound) const {
    if (candidate.kind == ItemKind::keepout || other.kind == ItemKind::keepout) {
        if (candidate.kind == other.kind || boxes_disjoint(cand_bound, other_bound)) return false;
        if (!touching(candidate.shape, other.shape)) return false;
        const Item& ko = candidate.kind == ItemKind::keepout ? candidate : other;
        const Item& cu = candidate.kind == ItemKind::keepout ? other : candidate;
        const bool inductor_sense_block = cu.sense && ko.owner.rfind("inductor_core_keepout_", 0) == 0;
        const bool inductor_opp_ref_via = cu.kind == ItemKind::via && cu.net != no_net && board_.references.count(cu.net) != 0 &&
                                          ko.owner.rfind("inductor_opp_keepout_", 0) == 0;
        return !((board_.iso_allows(ko.owner, cu.net) && !inductor_sense_block) || inductor_opp_ref_via);
    }
    const bool same_net = candidate.net != no_net && candidate.net == other.net;
    if (same_net && ((candidate.kind == ItemKind::via && other.kind == ItemKind::pad) ||
                     (other.kind == ItemKind::via && candidate.kind == ItemKind::pad))) {
        if (!board_.rules.pad_vias && (in_own_pad(candidate, other) || in_own_pad(other, candidate))) return true;
        if (straddles_own_pad(candidate, other) || straddles_own_pad(other, candidate)) return true;
    }
    const bool same = same_net && !kept_apart(candidate, other);
    if (candidate.drill > 0 && other.drill > 0) {
        const Point dc = drill_center(candidate), oc = drill_center(other);
        if (!(same && dc == oc) && discs_closer(dc, oc, candidate.drill / 2 + other.drill / 2 + board_.rules.hole_spacing))
            return true;
    }
    if (same) return false;
    if (same_net && candidate.sense != other.sense) {
        if (const std::optional<bool> clipped = tap_clipped_clash(board_, items_, tap_pads_, candidate, other)) return *clipped;
    }
    if (candidate.drill > 0 && other.guard > 0 && !box_apart_by(cand_bound, other_bound, other.guard) &&
        !apart(candidate.shape, other.shape, other.guard))
        return true;
    if (other.drill > 0 && candidate.guard > 0 && !box_apart_by(cand_bound, other_bound, candidate.guard) &&
        !apart(candidate.shape, other.shape, candidate.guard))
        return true;
    const Nm gap = board_.rules.between(candidate, other, board_.nets);
    if (!box_apart_by(cand_bound, other_bound, gap)) {
        if (candidate.shape.count == 1 && other.shape.count == 1) {
            if (discs_closer(candidate.shape.core[0], other.shape.core[0], gap + candidate.shape.radius + other.shape.radius))
                return true;
        } else if (!apart(candidate.shape, other.shape, gap)) {
            return true;
        }
    }
    return drill_clashes_shape(candidate, other, other_bound, board_.rules.hole_clearance) ||
           drill_clashes_shape(other, candidate, cand_bound, board_.rules.hole_clearance);
}

bool World::clash(const Item& candidate, const Item& other) const {
    return clash_with_bound(candidate, candidate.shape.bound(), other, other.shape.bound());
}

void World::conflicts_into(const Item& candidate, std::vector<std::size_t>& out, int ignore_net) const {
    out.clear();
    const Box cand_bound = candidate.shape.bound();
    each_near_filtered(candidate, ignore_net, [&](std::size_t id) {
        if (clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) out.push_back(id);
        return true;
    });
    if (out.size() > 1) std::sort(out.begin(), out.end());
}

bool World::first_conflict_ignoring(const Item& candidate, int ignore_net, std::size_t* first_blocker) const {
    bool hit = false;
    const Box cand_bound = candidate.shape.bound();
    each_near_filtered(candidate, ignore_net, [&](std::size_t id) {
        if (clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) {
            if (first_blocker != nullptr) *first_blocker = id;
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

bool World::first_conflict_ignoring(const Item& candidate, const std::vector<std::size_t>& ignored,
                                    std::size_t* first_blocker) const {
    bool hit = false;
    const Box cand_bound = candidate.shape.bound();
    each_near(candidate, [&](std::size_t id) {
        if (!ignored.empty() && std::find(ignored.begin(), ignored.end(), id) != ignored.end()) return true;
        if (clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) {
            if (first_blocker != nullptr) *first_blocker = id;
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

std::vector<std::size_t> World::conflicts(const Item& candidate) const {
    std::vector<std::size_t> found;
    conflicts_into(candidate, found, no_net);
    return found;
}

std::vector<std::size_t> World::meeting(const Item& candidate) const {
    std::vector<std::size_t> found;
    each_meeting(candidate, [&](std::size_t id) { found.push_back(id); });
    if (found.size() > 1) std::sort(found.begin(), found.end());
    return found;
}

std::optional<std::size_t> World::ref_layer(std::size_t layer) const {
    return layer < ref_layer_.size() ? ref_layer_[layer] : std::nullopt;
}

int World::ground_under(std::size_t layer, Point at) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return 0;
    const std::size_t plane = *ref_layer_[layer];
    return board_detail::ground_region_under(board_.rules.layers[plane], at, &planes_[plane]);
}

int World::ground_under_uniform(std::size_t layer, Point at, bool& uniform_void_free) const {
    uniform_void_free = false;
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return 0;
    const std::size_t plane = *ref_layer_[layer];
    const Layer& under = board_.rules.layers[plane];
    if (under.regions.empty()) return 0;
    if (board_detail::point_in_voids(at, under.voids)) return 0;
    bool cell_uniform = false;
    const std::optional<std::size_t> region = planes_[plane].region_at_uniform(under, at, cell_uniform);
    if (!region) return -1;
    if (cell_uniform) {
        const std::vector<std::uint64_t>& vbits = plane_cell_void_bits_[plane];
        if (vbits.empty()) {
            uniform_void_free = true;
        } else {
            const Nm step = static_cast<Nm>(constants::plane_cell.value);
            const Nm cols = planes_[plane].columns();
            const Nm c = (at.x - board_.outline.x0) / step;
            const Nm r = (at.y - board_.outline.y0) / step;
            const std::size_t idx = static_cast<std::size_t>(r * cols + c);
            constexpr std::size_t word_bits = std::numeric_limits<std::uint64_t>::digits;
            uniform_void_free = ((vbits[idx / word_bits] >> (idx % word_bits)) & 1u) == 0;
        }
    }
    return static_cast<int>(*region) + 1;
}

bool World::plane_box_uniform(std::size_t layer, Box box, int region_id) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return region_id == 0;
    const std::size_t plane = *ref_layer_[layer];
    const Layer& under = board_.rules.layers[plane];
    if (under.regions.empty()) return region_id == 0;
    if (region_id <= 0 || box.x0 > box.x1 || box.y0 > box.y1) return false;
    for (const Box& v : under.voids)
        if (!(box.x1 < v.x0 || box.x0 > v.x1 || box.y1 < v.y0 || box.y0 > v.y1)) return false;
    return planes_[plane].uniform_region(under, box, static_cast<std::int32_t>(region_id - 1));
}

bool World::gap_holds(std::size_t layer, Point at, int net) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return false;
    const std::size_t plane = *ref_layer_[layer];
    return board_detail::void_net_allowed(board_.rules.layers[plane].voids, void_allows_net_[plane], at, net);
}

int World::ref_net_at(std::size_t layer, Point at) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return no_net;
    const std::size_t plane = *ref_layer_[layer];
    return board_.rules.layers[plane].net_at(at, &planes_[plane]);
}

std::optional<Conflict> World::conflict(const Item& candidate) const {
    if (candidate.kind != ItemKind::keepout && !within(candidate.shape, board_.outline, board_.rules.edge_clearance))
        return Conflict{0, true};
    std::optional<std::size_t> least;
    const Box cand_bound = candidate.shape.bound();
    each_near(candidate, [&](std::size_t id) {
        if ((!least || id < *least) && clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) least = id;
        return true;
    });
    if (!least) return std::nullopt;
    return Conflict{*least, false};
}

bool World::has_conflict(const Item& candidate) const {
    if (candidate.kind != ItemKind::keepout && !within(candidate.shape, board_.outline, board_.rules.edge_clearance))
        return true;
    return !clear_of(candidate);
}

bool World::clear_of(const Item& candidate) const {
    bool clear = true;
    const Box cand_bound = candidate.shape.bound();
    each_near(candidate, [&](std::size_t id) {
        clear = !clash_with_bound(candidate, cand_bound, items_[id], bounds_[id]);
        return clear;
    });
    return clear;
}

bool World::has_pad_mask_dam(const Item& drilled, Nm dam, Nm vip_inset) const {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || dam <= 0 || smd_layers_.empty()) return true;
    const Nm general_dam = static_cast<Nm>(constants::via_foreign_pad_dam.value);
    const Nm power_dam = static_cast<Nm>(constants::power_via_foreign_pad_dam.value);
    const Box box = layout::grown(drilled.shape.bound(), std::max({dam, general_dam, power_dam}) + 1);
    const bool drilled_power = board_detail::wide_power_item(board_.rules, board_.nets, drilled);
    const Nm low_column = std::clamp<Nm>(board_detail::floor_cell(box.x0) - grid_column_, 0, grid_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(board_detail::floor_cell(box.x1) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(board_detail::floor_cell(box.y0) - grid_row_, 0, grid_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(board_detail::floor_cell(box.y1) - grid_row_, 0, grid_rows_ - 1);
    const std::size_t stride = static_cast<std::size_t>(grid_columns_ * grid_rows_);
    for (std::size_t idx = 0; idx < smd_layers_.size(); ++idx) {
        const std::size_t layer = smd_layers_[idx];
        if (layer < drilled.first || layer > drilled.last) continue;
        const std::size_t base = idx * stride;
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row) {
                const std::size_t cell_idx = base + static_cast<std::size_t>(column * grid_rows_ + row);
                for (const std::size_t e_idx : smd_pad_grid_[cell_idx]) {
                    const SmdPadEntry& entry = smd_pads_[e_idx];
                    const std::size_t id = entry.id;
                    const Item& other = items_[id];
                    if (other.net != drilled.net) {
                        if (other.net == no_net || !board_detail::within_reach(box, bounds_[id])) continue;
                        const Nm foreign_dam = (drilled_power || entry.wide_power)
                                                   ? std::max(dam, power_dam)
                                                   : std::max(dam, general_dam);
                        if (!apart(drilled.shape, other.shape, foreign_dam)) return false;
                        continue;
                    }
                    if (!board_detail::within_reach(box, entry.pad_box)) continue;
                    if (!board_detail::within_reach(box, entry.dam_bound)) continue;
                    if (!apart(drilled.shape, entry.dam_shape, dam) &&
                        !contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset))
                        return false;
                }
                for (const std::size_t p_idx : custom_pad_part_grid_[cell_idx]) {
                    const CustomPadPart& part = board_.custom_pad_parts[p_idx];
                    if (part.net != drilled.net || !board_detail::within_reach(box, part.shape.bound())) continue;
                    const Item& parent = items_[part.pad_id];
                    if (!contains_disc(parent.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset) &&
                        !apart(drilled.shape, part.shape, dam) &&
                        !contains_disc(part.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset))
                        return false;
                }
            }
    }
    return true;
}

std::uint8_t World::xtalk_flags(int net) const {
    return net >= 0 && static_cast<std::size_t>(net) < xtalk_flags_.size() ? xtalk_flags_[static_cast<std::size_t>(net)] : 0;
}

XtalkMask World::xtalk_axes(std::size_t layer, Point at, int net, int partner, Nm coplanar_reach, Nm broadside_reach) const {
    XtalkMask mask{};
    if (layer >= adj_signal_.size()) return mask;
    const std::uint8_t raw_self = xtalk_flags(net);
    const std::uint8_t self = raw_self != 0 ? raw_self : std::uint8_t{1};
    const auto scan_layer = [&](std::size_t target_layer, Nm reach, std::uint8_t& out) {
        if (reach <= 0) return;
        const Shape probe = disc(at, 0);
        const Box probe_box{at.x - reach, at.y - reach, at.x + reach, at.y + reach};
        each_bucket(target_layer, target_layer, probe_box, [&](std::size_t slot) {
            for (const std::size_t id : xtalk_grid_[slot]) {
                if (!live_[id] || !board_detail::within_reach(probe_box, bounds_[id])) continue;
                const Item& item = items_[id];
                if (item.net == net || item.net == partner || item.shape.count < 2) continue;
                const std::uint8_t other = xtalk_flags(item.net);
                const bool victim_vs_aggressor =
                    ((self & 1) != 0 && (other & 2) != 0) || ((self & 2) != 0 && ((other & 1) != 0 || item.sense));
                if (!victim_vs_aggressor) continue;
                if (!apart(probe, item.shape, reach))
                    out = static_cast<std::uint8_t>(out | xtalk_axis_bit(item.shape.core[0], item.shape.core[1]));
            }
        });
    };
    scan_layer(layer, coplanar_reach, mask.coplanar);
    for (const std::size_t adj : adj_signal_[layer]) scan_layer(adj, broadside_reach, mask.broadside);
    return mask;
}

}
