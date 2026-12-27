#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace detail {
bool variant_is_true_2d_bga(const Variant& variant);
}
namespace {

constexpr NamedConstant bga_opposite_shadow_margin_nm{"bga_opposite_shadow_margin_nm", 240000, "nm", "physical",
    "radial via-shadow margin grown around a fine-pitch array or mezzanine pad hull blocking opposite-face multi-pin components"};
constexpr NamedConstant bga_shadow_multipin_min{"bga_shadow_multipin_min", 8, "pins", "policy",
    "minimum pad count for an opposite-face component blocked from overlapping a fine-pitch array via shadow while permitting two-pin passives"};
constexpr NamedConstant bga_shadow_mezzanine_min_pads{"bga_shadow_mezzanine_min_pads", 32, "pads", "physical",
    "minimum pad count identifying a fixed module mezzanine connector whose opposite-face escape shadow blocks multi-pin components"};
[[maybe_unused]] constexpr std::array layout_kernel_clearance_registry{
    bga_opposite_shadow_margin_nm, bga_shadow_multipin_min, bga_shadow_mezzanine_min_pads};

bool via_shadow_conflict(const Problem& problem, std::size_t first, const KernelDetail::Shape& first_shape,
                         Face first_face, std::size_t second, const KernelDetail::Shape& second_shape,
                         Face second_face) {
    const Part& above = problem.parts[first];
    const Part& below = problem.parts[second];
    if ((above.fixed && below.fixed) || !first_shape.pads || !second_shape.pads) return false;
    const Nm margin = static_cast<Nm>(bga_opposite_shadow_margin_nm.value);
    if (!overlaps(grown(*first_shape.pads, margin), *second_shape.pads)) return false;
    const Variant& first_var = problem.footprints[above.footprint].on(first_face);
    const Variant& second_var = problem.footprints[below.footprint].on(second_face);
    const std::size_t min_multi = static_cast<std::size_t>(bga_shadow_multipin_min.value);
    const bool first_multi = first_var.pads.size() >= min_multi &&
                             above.part_class != PartClass::mounting_hole &&
                             above.part_class != PartClass::fiducial;
    const bool second_multi = second_var.pads.size() >= min_multi &&
                              below.part_class != PartClass::mounting_hole &&
                              below.part_class != PartClass::fiducial;
    if (!first_multi || !second_multi) return false;
    const std::size_t min_conn = static_cast<std::size_t>(bga_shadow_mezzanine_min_pads.value);
    const bool first_caster = (above.fixed && above.module && first_var.pads.size() >= min_conn) ||
                              detail::variant_is_true_2d_bga(first_var);
    const bool second_caster = (below.fixed && below.module && second_var.pads.size() >= min_conn) ||
                               detail::variant_is_true_2d_bga(second_var);
    return first_caster || second_caster;
}

bool obstacle_blocks_shape(const KernelDetail::Shape& shape, Face face, const Obstacle& obstacle, Nm need) {
    if (detail::aabb_apart(shape.lane, obstacle.box, need + 1) || gap_at_least(shape.lane, obstacle.box, need + 1))
        return false;
    const bool faced = face == Face::top ? obstacle.top : obstacle.bottom;
    const Box obs_aabb = obstacle.disc ? detail::seat_box(*obstacle.disc) : obstacle.box;
    for (const auto& land : shape.lands) {
        const bool shares = land.through || faced;
        if (!shares || (land.net != no_net && land.net == obstacle.net)) continue;
        if (detail::aabb_apart(land.box, obs_aabb, need)) continue;
        const bool clear = obstacle.disc ? gap_at_least(land.box, *obstacle.disc, need)
                                         : gap_at_least(land.box, obstacle.box, need);
        if (!clear) return true;
    }
    for (const KernelDetail::Exit& exit : shape.exits) {
        if (exit.net != no_net && exit.net == obstacle.net) continue;
        if (detail::aabb_apart(exit.hull, obs_aabb, need)) continue;
        if (!exit.inward && faced &&
            !(obstacle.disc ? gap_at_least(exit.box, *obstacle.disc, need)
                            : gap_at_least(exit.box, obstacle.box, need)))
            return true;
        if (!(obstacle.disc ? gap_at_least(exit.seat, *obstacle.disc, need)
                            : gap_at_least(obstacle.box, exit.seat, need)))
            return true;
    }
    return false;
}

bool boxes_overlap_courts(const std::vector<Box>& boxes, const KernelDetail::Shape& other) {
    if (boxes.empty() || (other.courts.empty() && other.discs.empty())) return false;
    const Box& bound = other.court_bound;
    for (const Box& box : boxes) {
        if (!overlaps(box, bound)) continue;
        for (const Box& court : other.courts)
            if (overlaps(box, court)) return true;
        for (const Disc& disc : other.discs)
            if (overlaps(box, disc)) return true;
    }
    return false;
}

template <typename PredA, typename PredB>
bool either_pair(const Part& a, const Part& b, PredA pred_a, PredB pred_b) {
    return (pred_a(a) && pred_b(b)) || (pred_a(b) && pred_b(a));
}

bool mounting_hole_standoff_breach(const Part& a, const KernelDetail::Shape& a_shape,
                                   const Part& b, const KernelDetail::Shape& b_shape) {
    return !(a.fixed && b.fixed) && detail::is_mounting_hole(a) != detail::is_mounting_hole(b) &&
           a.part_class != PartClass::fiducial && b.part_class != PartClass::fiducial &&
           !KernelDetail::courts_apart_bounded(a_shape, b_shape,
                                               static_cast<Nm>(constants::mounting_hole_standoff.value));
}

std::optional<Breach> self_edge_breach(const Problem& problem, const Board& board, const Part& item,
                                       const KernelDetail::Shape& shape) {
    const Box outline = board.outline();
    const bool mlcc = problem.rules.edge_clearance > 0 && detail::is_smd_mlcc(item, !shape.holes.empty());
    const Nm edge = detail::mlcc_edge_clearance(problem, item, !shape.holes.empty());
    if (shape.pads && !inside(*shape.pads, grown(outline, -edge))) return Breach::off_board;
    if (mlcc && !inside(shape.body, grown(outline, -edge))) return Breach::off_board;
    if (problem.rules.via_edge > 0 && !shape.via_sites.empty()) {
        const Box inner = grown(outline, -problem.rules.via_edge);
        for (const Point& at : shape.via_sites)
            if (!inside(Box{at.x, at.y, at.x, at.y}, inner)) return Breach::via_field;
    }
    if (!item.edge && problem.rules.edge_setback > 0 &&
        !inside(shape.gate, grown(outline, -problem.rules.edge_setback)))
        return Breach::off_board;
    if (!item.fixed && !item.edge) {
        const Box legal = grown(outline, -problem.rules.edge_clearance);
        if (std::any_of(shape.exits.begin(), shape.exits.end(),
                        [&](const KernelDetail::Exit& exit) { return !inside(exit.hull, legal); }))
            return Breach::exit;
    }
    return std::nullopt;
}

bool self_plane_breach(const Problem& problem, const Board& board, const Part& item,
                       const KernelDetail::Shape& shape, const Pose& pose) {
    if (item.fixed || problem.rules.plane_margin <= 0) return false;
    const Box outline = board.outline();
    Box relief = grown(outline, -problem.rules.plane_margin);
    if (item.edge)
        relief = turned(item.edge->mouth_on(pose.face), pose.turn).y != 0
                     ? Box{relief.x0, outline.y0, relief.x1, outline.y1}
                     : Box{outline.x0, relief.y0, outline.x1, relief.y1};
    for (const auto& land : shape.lands)
        if (land.through && land.net != no_net &&
            problem.nets[static_cast<std::size_t>(land.net)].category == Category::plane &&
            !inside(land.box, relief))
            return true;
    return false;
}

}

bool Kernel::copper_clear(const Shape& shape, Face face) const {
    if (!index_->has_obstacles) return true;
    const Nm need = problem_.rules.copper_clearance;
    if (detail::aabb_apart(shape.lane, index_->obstacles_bound, need + 1) ||
        gap_at_least(shape.lane, index_->obstacles_bound, need + 1))
        return true;
    const Obstacle* obstacles = problem_.obstacles.data();
    if (!index_->obstacle_csr_ready) {
        for (std::size_t index = 0; index < problem_.obstacles.size(); ++index)
            if (obstacle_blocks_shape(shape, face, obstacles[index], need)) return false;
        return true;
    }
    const Box reach = grown(shape.lane, std::max<Nm>(0, need));
    const Nm c0 = std::max(index_->obstacle_col0, detail::cell_of(reach.x0));
    const Nm c1 = std::min(index_->obstacle_col0 + index_->obstacle_cols - 1, detail::cell_of(reach.x1));
    const Nm r0 = std::max(index_->obstacle_row0, detail::cell_of(reach.y0));
    const Nm r1 = std::min(index_->obstacle_row0 + index_->obstacle_rows - 1, detail::cell_of(reach.y1));
    if (c0 > c1 || r0 > r1) return true;
    if (++obstacle_epoch_ == 0) {
        std::fill(seen_obstacle_.begin(), seen_obstacle_.end(), 0);
        obstacle_epoch_ = 1;
    }
    const std::uint32_t mark = obstacle_epoch_;
    std::uint32_t* seen = seen_obstacle_.data();
    const std::uint32_t* offsets = index_->obstacle_offsets.data();
    const std::uint32_t* indices = index_->obstacle_indices.data();
    const Nm rows = index_->obstacle_rows;
    for (Nm column = c0; column <= c1; ++column) {
        const std::size_t col_base = static_cast<std::size_t>((column - index_->obstacle_col0) * rows);
        for (Nm row = r0; row <= r1; ++row) {
            const std::size_t cell = col_base + static_cast<std::size_t>(row - index_->obstacle_row0);
            for (std::uint32_t pos = offsets[cell], end = offsets[cell + 1]; pos < end; ++pos) {
                const std::size_t index = indices[pos];
                if (seen[index] == mark) continue;
                seen[index] = mark;
                if (obstacle_blocks_shape(shape, face, obstacles[index], need)) return false;
            }
        }
    }
    return true;
}

Nm Kernel::rules_reach() const {
    return std::max({problem_.rules.via_pad, problem_.rules.via_ground, problem_.rules.via_hole});
}

std::vector<Point> Kernel::via_sites_at(std::size_t owner, const Pose& pose) const {
    const Part& item = problem_.parts[owner];
    std::vector<Point> out;
    out.reserve(item.via_sites.size());
    detail::append_via_sites(item, mirrors_across_x(problem_.footprints[item.footprint]), pose, out);
    return out;
}

bool Kernel::via_closes_exit(const std::vector<Point>& sites, const Shape& guest) const {
    if (sites.empty() || guest.exits.empty()) return false;
    const Rules& rules = problem_.rules;
    const Nm lane_reach = rules_reach() + rules.exit_drill;
    const Nm hole_clear = rules.exit_drill > 0 ? rules.via_hole + (rules.exit_drill + 1) / 2 : Nm{0};
    const Nm exit_need = std::max(rules.via_pad, hole_clear);
    for (const Point& at : sites) {
        if (detail::aabb_apart_point(at, guest.lane, lane_reach)) continue;
        const Box point{at.x, at.y, at.x, at.y};
        if (gap_at_least(point, guest.lane, lane_reach)) continue;
        for (const Exit& exit : guest.exits) {
            if (exit.net != no_net && exit.net == rules.via_net) continue;
            if (detail::aabb_apart_point(at, exit.hull, exit_need)) continue;
            if (!exit.inward && !gap_at_least(point, exit.box, rules.via_pad)) return true;
            if (!detail::via_site_clears_seat(at, exit.seat, rules.via_pad, hole_clear)) return true;
        }
    }
    return false;
}

bool Kernel::via_blocked(const Shape& owner_shape, const Shape& guest) const {
    if (owner_shape.via_sites.empty()) return false;
    const Rules& rules = problem_.rules;
    const Nm reach = rules_reach();
    const bool near_exits = !guest.exits.empty() &&
                            !detail::aabb_apart(owner_shape.via_field, guest.lane, reach + rules.exit_drill) &&
                            !gap_at_least(owner_shape.via_field, guest.lane, reach + rules.exit_drill);
    const bool near_lands = !detail::aabb_apart(owner_shape.via_field, guest.bound, reach) &&
                            !gap_at_least(owner_shape.via_field, guest.bound, reach);
    if (!near_exits && !near_lands) return false;
    if (near_exits && via_closes_exit(owner_shape.via_sites, guest)) return true;
    if (!near_lands || guest.lands.empty()) return false;
    Box lands_bound = guest.lands.front().box;
    Nm max_site_need = reach;
    const bool filter_sites = owner_shape.via_sites.size() >= 4 && guest.lands.size() >= 4;
    if (filter_sites) {
        for (const Land& land : guest.lands) {
            lands_bound = united(lands_bound, land.box);
            if (land.drill > 0) {
                const Point c = land.disc.centre;
                lands_bound = united(lands_bound, Box{c.x, c.y, c.x, c.y});
                max_site_need = std::max(max_site_need, rules.via_hole + (land.drill + 1) / 2);
            }
        }
    }
    for (const Point& at : owner_shape.via_sites) {
        if (filter_sites && detail::aabb_apart_point(at, lands_bound, max_site_need)) continue;
        const Box point{at.x, at.y, at.x, at.y};
        for (const Land& land : guest.lands) {
            const Nm need = land.net != no_net && land.net == rules.via_net ? rules.via_ground : rules.via_pad;
            if (!detail::aabb_apart_point(at, land.box, need) && !gap_at_least(point, land.box, need)) return true;
            if (land.drill > 0) {
                const Nm drill_need = rules.via_hole + (land.drill + 1) / 2;
                const Box centre{land.disc.centre.x, land.disc.centre.y, land.disc.centre.x, land.disc.centre.y};
                if (!detail::aabb_apart_point(at, centre, drill_need) && !gap_at_least(point, centre, drill_need))
                    return true;
            }
        }
    }
    return false;
}

bool Kernel::fixed_together(std::size_t first, std::size_t second) const {
    return problem_.parts[first].fixed && problem_.parts[second].fixed;
}

bool Kernel::shares_diff_pair(std::size_t first, std::size_t second) const {
    if (!index_->has_diff_peer[first] || !index_->has_diff_peer[second]) return false;
    const auto& peers = index_->diff_peers[first];
    return std::binary_search(peers.begin(), peers.end(), second);
}

bool Kernel::held_together(std::size_t first, std::size_t second) const {
    if (problem_.parts[first].fixed && problem_.parts[second].fixed) return true;
    const auto& first_fields = field_state_->fields[first];
    const auto& second_fields = field_state_->fields[second];
    return std::any_of(first_fields.begin(), first_fields.end(), [&](std::size_t field) {
        return std::find(second_fields.begin(), second_fields.end(), field) != second_fields.end();
    });
}

bool Kernel::exits_clear(const Shape& subject, const Shape& other, bool same_face, bool tracks) const {
    const Nm copper_clear = problem_.rules.copper_clearance;
    if (subject.exits.empty() || other.lands.empty() ||
        detail::aabb_apart(subject.lane, other.bound, copper_clear) ||
        gap_at_least(subject.lane, other.bound, copper_clear))
        return true;
    for (const Exit& exit : subject.exits) {
        if (detail::aabb_apart(exit.hull, other.bound, copper_clear) ||
            gap_at_least(exit.hull, other.bound, copper_clear))
            continue;
        const Nm exit_clear = land_clearance(exit.net);
        for (const Land& land : other.lands) {
            if (land.net != no_net && land.net == exit.net) continue;
            const Nm need = std::max(exit_clear, land_clearance(land.net));
            if (detail::aabb_apart(exit.hull, KernelDetail::land_aabb(land), need)) continue;
            if (!exit.inward && tracks && (same_face || land.through) &&
                !(land.disc.radius > 0 ? gap_at_least(exit.box, land.disc, need) : gap_at_least(exit.box, land.box, need)))
                return false;
            if (!(land.disc.radius > 0 ? gap_at_least(exit.seat, land.disc, need) : gap_at_least(land.box, exit.seat, need)))
                return false;
        }
    }
    return true;
}

Nm Kernel::land_clearance(int net) const {
    return net == no_net ? problem_.rules.copper_clearance : problem_.nets[static_cast<std::size_t>(net)].clearance;
}

Nm Kernel::spacing_needed(std::size_t first, std::size_t second) const {
    const Part& a = problem_.parts[first];
    const Part& b = problem_.parts[second];
    const Nm wanted = std::max(a.spacing, b.spacing);
    if (wanted <= 0 || (a.fixed && b.fixed)) return 0;
    if (index_->spacing_limits.empty()) return wanted;
    const auto found = index_->spacing_limits.find(
        detail::key_of(static_cast<Nm>(std::min(first, second)), static_cast<Nm>(std::max(first, second))));
    return found == index_->spacing_limits.end() ? wanted : std::min(wanted, found->second);
}

bool Kernel::lands_clear(const Shape& first, Face first_face, const Shape& second, Face second_face) const {
    if (first.lands.empty() || second.lands.empty()) return true;
    const bool diff_face = first_face != second_face;
    if (diff_face && first.holes.empty() && second.holes.empty()) return true;
    const Nm copper_clear = problem_.rules.copper_clearance;
    if (detail::aabb_apart(first.bound, second.bound, copper_clear) ||
        gap_at_least(first.bound, second.bound, copper_clear))
        return true;
    const bool swap_order = diff_face && first.holes.empty();
    const Shape& outer = swap_order ? second : first;
    const Shape& inner = swap_order ? first : second;
    const bool only_outer_through = diff_face && inner.holes.empty();
    const bool filter_outer = outer.lands.size() >= 4 && inner.lands.size() >= 4;
    Box inner_bound{};
    Nm max_inner_clear = copper_clear;
    if (filter_outer) {
        inner_bound = KernelDetail::land_aabb(inner.lands.front());
        for (const Land& b : inner.lands) {
            inner_bound = united(inner_bound, KernelDetail::land_aabb(b));
            max_inner_clear = std::max(max_inner_clear, land_clearance(b.net));
        }
    }
    for (const auto& a : outer.lands) {
        if (only_outer_through && !a.through) continue;
        const Nm a_clear = land_clearance(a.net);
        const Box a_aabb = KernelDetail::land_aabb(a);
        if (filter_outer && detail::aabb_apart(a_aabb, inner_bound, std::max(a_clear, max_inner_clear))) continue;
        for (const auto& b : inner.lands) {
            if (diff_face && !a.through && !b.through) continue;
            if (a.net != no_net && a.net == b.net) continue;
            const Nm need = std::max(a_clear, land_clearance(b.net));
            if (detail::aabb_apart(a_aabb, KernelDetail::land_aabb(b), need)) continue;
            if (!detail::land_gap_at_least(a.box, a.disc, b.box, b.disc, need)) return false;
        }
    }
    return true;
}

bool KernelDetail::courts_apart_bounded(const Shape& a, const Shape& b, Nm need) {
    if ((a.courts.empty() && a.discs.empty()) || (b.courts.empty() && b.discs.empty())) return true;
    if (detail::aabb_apart(a.court_bound, b.court_bound, need)) return true;
    if (need > 0 && gap_at_least(a.court_bound, b.court_bound, need)) return true;
    return detail::courts_apart(a.courts, a.discs, b.courts, b.discs, need);
}

bool KernelDetail::courts_overlap_bounded(const Shape& a, const Shape& b) {
    return Kernel::court_bounds_overlap(a, b) && detail::courts_overlap(a.courts, a.discs, b.courts, b.discs);
}

bool KernelDetail::tht_solder_clear(const Part& tht_part, const Shape& tht_shape, const Shape& smd_shape) {
    if (detail::is_mounting_hole(tht_part) || tht_shape.holes.empty() || smd_shape.lands.empty()) return true;
    const Nm need = static_cast<Nm>(constants::tht_solder_clearance.value);
    if (detail::aabb_apart(tht_shape.bound, smd_shape.bound, need) ||
        gap_at_least(tht_shape.bound, smd_shape.bound, need))
        return true;
    for (const auto& hole : tht_shape.lands) {
        if (!hole.through || hole.drill <= 0) continue;
        const Box hole_aabb = land_aabb(hole);
        for (const auto& pad : smd_shape.lands) {
            if (pad.through) continue;
            if (detail::aabb_apart(hole_aabb, land_aabb(pad), need)) continue;
            if (!detail::land_gap_at_least(hole.box, hole.disc, pad.box, pad.disc, need)) return false;
        }
    }
    return true;
}

std::optional<Breach> KernelDetail::emi_and_standoff_breach(const Kernel& kernel, std::size_t first,
                                                            const Shape& first_shape, std::size_t second,
                                                            const Shape& second_shape, bool same_face) {
    const Part& a = kernel.problem().parts[first];
    const Part& b = kernel.problem().parts[second];
    const auto is_source = [](const Part& p) { return p.field_source; };
    const auto is_sensitive = [](const Part& p) { return p.field_sensitive; };
    const auto is_emi_conn = [](const Part& p) { return detail::emi_sensitive_connector(p); };
    const bool check_emi = !same_face || (kernel.index_->part_group[first] != kernel.index_->part_group[second] &&
                                          !(a.fixed && b.fixed));
    if (check_emi && either_pair(a, b, is_source, is_sensitive) &&
        !courts_apart_bounded(first_shape, second_shape, static_cast<Nm>(constants::inductor_emi_fringe.value)))
        return Breach::under_inductor;
    if (!(a.fixed && b.fixed) && either_pair(a, b, is_source, is_emi_conn) &&
        !courts_apart_bounded(first_shape, second_shape,
                              static_cast<Nm>(constants::inductor_connector_emi_fringe.value)))
        return Breach::under_inductor;
    return std::nullopt;
}

std::optional<Breach> KernelDetail::opposite_face_court_pair(const Kernel& kernel, std::size_t first,
                                                             const Shape& first_shape, std::size_t second,
                                                             const Shape& second_shape) {
    const Part& above = kernel.problem().parts[first];
    const Part& below = kernel.problem().parts[second];
    const bool overlap = courts_overlap_bounded(first_shape, second_shape);
    if ((above.isolated || below.isolated) && overlap) return Breach::overlap;
    if (mounting_hole_standoff_breach(above, first_shape, below, second_shape)) return Breach::overlap;
    if (const auto emi = emi_and_standoff_breach(kernel, first, first_shape, second, second_shape, false)) return emi;
    const auto is_ic = [](const Part& p) { return p.part_class == PartClass::integrated_circuit; };
    if (!(above.fixed && below.fixed) && overlap) {
        if (either_pair(above, below, [](const Part& p) { return p.field_source; }, is_ic))
            return Breach::under_inductor;
        const bool same_group = kernel.index_->part_group[first] == kernel.index_->part_group[second];
        if (either_pair(above, below, [](const Part& p) { return p.part_class == PartClass::crystal; }, is_ic) ||
            (above.thermal_hot && below.thermal_hot) ||
            (!same_group && either_pair(above, below, [](const Part& p) { return p.thermal_hot; },
                                        [](const Part& p) { return p.field_sensitive; })) ||
            either_pair(above, below, [](const Part& p) { return p.part_class == PartClass::control_switch; }, is_ic) ||
            (detail::mating_flex_source(above) && detail::flex_sensitive_mlcc(below, second_shape.body)) ||
            (detail::mating_flex_source(below) && detail::flex_sensitive_mlcc(above, first_shape.body)) ||
            either_pair(above, below, [](const Part& p) { return p.part_class == PartClass::test_point; },
                        [](const Part& p) { return detail::test_point_opposite_forbidden(p); }))
            return Breach::overlap;
    }
    return std::nullopt;
}

std::optional<Breach> KernelDetail::opposite_face_breach(const Kernel& kernel, std::size_t first,
                                                         const Shape& first_shape, Face first_face,
                                                         std::size_t second, const Shape& second_shape,
                                                         Face second_face) {
    if (const auto court = opposite_face_court_pair(kernel, first, first_shape, second, second_shape)) return court;
    const Part& above = kernel.problem().parts[first];
    const Part& below = kernel.problem().parts[second];
    if (!(above.fixed && below.fixed)) {
        if (kernel.shares_diff_pair(first, second) &&
            !courts_apart_bounded(first_shape, second_shape, static_cast<Nm>(constants::diff_opposite_face_gap.value)))
            return Breach::overlap;
        if (boxes_overlap_courts(first_shape.ep_pads, second_shape) ||
            boxes_overlap_courts(second_shape.ep_pads, first_shape))
            return Breach::overlap;
        if ((below.part_class == PartClass::capacitor &&
             boxes_overlap_courts(first_shape.hot_power_pads, second_shape)) ||
            (above.part_class == PartClass::capacitor &&
             boxes_overlap_courts(second_shape.hot_power_pads, first_shape)))
            return Breach::overlap;
        if (via_shadow_conflict(kernel.problem(), first, first_shape, first_face, second, second_shape, second_face))
            return Breach::overlap;
    }
    if (boxes_overlap_courts(first_shape.holes, second_shape) ||
        boxes_overlap_courts(second_shape.holes, first_shape))
        return Breach::overlap;
    if (!(above.fixed && below.fixed) && !above.module && !below.module &&
        (!tht_solder_clear(above, first_shape, second_shape) ||
         !tht_solder_clear(below, second_shape, first_shape)))
        return Breach::overlap;
    if (!kernel.lands_clear(first_shape, first_face, second_shape, second_face)) return Breach::copper;
    if (!kernel.fixed_together(first, second) &&
        (!kernel.exits_clear(first_shape, second_shape, false, true) ||
         !kernel.exits_clear(second_shape, first_shape, false, true)))
        return Breach::exit;
    return std::nullopt;
}

std::optional<Breach> KernelDetail::same_face_breach(const Kernel& kernel, std::size_t first, const Shape& first_shape,
                                                     Face first_face, std::size_t second, const Shape& second_shape,
                                                     Face second_face, Nm guard) {
    const Part& a = kernel.problem().parts[first];
    const Part& b = kernel.problem().parts[second];
    if (courts_overlap_bounded(first_shape, second_shape)) return Breach::overlap;
    if (mounting_hole_standoff_breach(a, first_shape, b, second_shape)) return Breach::overlap;
    if (!kernel.lands_clear(first_shape, first_face, second_shape, second_face)) return Breach::copper;
    if (!kernel.fixed_together(first, second) &&
        (!kernel.exits_clear(first_shape, second_shape, true, true) ||
         !kernel.exits_clear(second_shape, first_shape, true, true)))
        return Breach::exit;
    if (kernel.index_->has_spacing) {
        const Nm spacing = kernel.spacing_needed(first, second);
        if (spacing > 0 && !courts_apart_bounded(first_shape, second_shape, spacing))
            return Breach::spacing;
    }
    if (const auto emi = emi_and_standoff_breach(kernel, first, first_shape, second, second_shape, true)) return emi;
    if (a.fanout_subject && kernel.crowds(b, a) && !gap_at_least(first_shape.body, second_shape.body, a.fanout_need) &&
        detail::beside_escape(first_shape.escape, first_shape.body, second_shape.body, guard))
        return Breach::fanout;
    if (b.fanout_subject && kernel.crowds(a, b) && !gap_at_least(first_shape.body, second_shape.body, b.fanout_need) &&
        detail::beside_escape(second_shape.escape, second_shape.body, first_shape.body, guard))
        return Breach::fanout;
    return std::nullopt;
}

std::optional<Breach> Kernel::self_breach(std::size_t part, const Shape& shape, const Pose& pose) const {
    const Part& item = problem_.parts[part];
    if (const auto edge_breach = self_edge_breach(problem_, board_, item, shape)) return edge_breach;
    if (item.corner && pose.at != corner_site(board_, *item.corner)) return Breach::corner;
    if (!item.fixed && !copper_clear(shape, pose.face)) return Breach::copper;
    for (std::size_t reserve = 0; reserve < reserve_boxes_.size(); ++reserve) {
        if (overlaps(shape.bound, reserve_boxes_[reserve]) &&
            detail::reserve_blocks_part(problem_, *field_state_, index_->reserve_guest, reserve, part, pose.face,
                                        !shape.holes.empty()))
            return Breach::reserved;
    }
    if (self_plane_breach(problem_, board_, item, shape, pose)) return Breach::off_board;
    if (pose.face == Face::bottom && item.top_only) return Breach::bottom_face;
    if (!detail::module_body_clearance_met(problem_, board_, item, pose.face, shape.bound))
        return Breach::module_core;
    return std::nullopt;
}

std::optional<Breach> Kernel::pair_breach(std::size_t first, const Shape& first_shape, Face first_face,
                                          std::size_t second, const Shape& second_shape, Face second_face,
                                          Nm guard) const {
    if (first_face != second_face)
        return KernelDetail::opposite_face_breach(*this, first, first_shape, first_face, second, second_shape,
                                                  second_face);
    return KernelDetail::same_face_breach(*this, first, first_shape, first_face, second, second_shape, second_face,
                                          guard);
}

}
