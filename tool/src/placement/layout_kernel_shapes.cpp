#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

constexpr NamedConstant pad_mask_dam_nm{"pad_mask_dam_nm", 120000, "nm", "policy",
    "minimum solder-mask dam standoff preserved between a flanked SMD pad and its inward fanout via seat"};
constexpr NamedConstant bga_min_pads{"bga_min_pads", 16, "pads", "physical",
    "minimum single-layer surface-mount pad count for a two-dimensional array footprint"};
constexpr NamedConstant bga_max_pitch_nm{"bga_max_pitch_nm", 850000, "nm", "physical",
    "maximum modal nearest-neighbor pad pitch identifying fine-pitch array footprints requiring opposite-face via-shadow clearance"};
constexpr NamedConstant bga_max_interior_pad_nm{"bga_max_interior_pad_nm", 1000000, "nm", "physical",
    "maximum pad span for an interior array pad distinguishing array balls from large thermal pads"};
constexpr NamedConstant bga_min_interior_names{"bga_min_interior_names", 4, "pads", "physical",
    "minimum distinct interior pad names inside the outer perimeter ring confirming a two-dimensional array"};
constexpr NamedConstant bga_perimeter_inset_factor{"bga_perimeter_inset_factor", 0.5, "ratio", "physical",
    "fraction of modal pad pitch inset from outer pad-center bounds defining the interior array ring"};
constexpr NamedConstant bga_pitch_cluster_tol_nm{"bga_pitch_cluster_tol_nm", 20000, "nm", "policy",
    "distance tolerance grouping nearest-neighbor pad pitches when finding the modal array pitch"};
constexpr NamedConstant bga_coincident_pad_eps_nm{"bga_coincident_pad_eps_nm", 1000, "nm", "policy",
    "minimum center separation ignoring coincident duplicate pads during nearest-neighbor pitch scan"};
[[maybe_unused]] constexpr std::array layout_kernel_shapes_registry{
    pad_mask_dam_nm, bga_min_pads, bga_max_pitch_nm, bga_max_interior_pad_nm,
    bga_min_interior_names, bga_perimeter_inset_factor, bga_pitch_cluster_tol_nm,
    bga_coincident_pad_eps_nm};

struct SmdPadNm {
    std::string_view name;
    double cx = 0.0;
    double cy = 0.0;
    double span = 0.0;
};

double modal_variant_pitch_nm(std::vector<SmdPadNm>& pads) {
    std::sort(pads.begin(), pads.end(), [](const SmdPadNm& a, const SmdPadNm& b) {
        return a.cx != b.cx ? a.cx < b.cx : a.cy < b.cy;
    });
    const double eps = bga_coincident_pad_eps_nm.value;
    const double eps2 = eps * eps;
    std::vector<double> dists;
    dists.reserve(pads.size());
    for (std::size_t i = 0; i < pads.size(); ++i) {
        double best2 = std::numeric_limits<double>::infinity();
        for (std::size_t j = i + 1; j < pads.size(); ++j) {
            const double dx = pads[j].cx - pads[i].cx;
            if (dx * dx >= best2) break;
            const double dy = pads[j].cy - pads[i].cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 > eps2 && d2 < best2) best2 = d2;
        }
        for (std::size_t j = i; j > 0; --j) {
            const double dx = pads[i].cx - pads[j - 1].cx;
            if (dx * dx >= best2) break;
            const double dy = pads[i].cy - pads[j - 1].cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 > eps2 && d2 < best2) best2 = d2;
        }
        if (std::isfinite(best2)) dists.push_back(std::sqrt(best2));
    }
    if (dists.empty()) return 0.0;
    std::sort(dists.begin(), dists.end());
    const double tol = bga_pitch_cluster_tol_nm.value;
    std::size_t best_start = 0, best_len = 0, left = 0;
    for (std::size_t right = 0; right < dists.size(); ++right) {
        while (dists[right] - dists[left] > tol) ++left;
        const std::size_t len = right - left + 1;
        if (len > best_len) {
            best_len = len;
            best_start = left;
        }
    }
    return dists[best_start + best_len / 2];
}

bool same_lands(const std::vector<KernelDetail::Land>& x, const std::vector<KernelDetail::Land>& y) {
    if (x.size() != y.size()) return false;
    for (std::size_t index = 0; index < x.size(); ++index)
        if (x[index].box != y[index].box || x[index].net != y[index].net || x[index].through != y[index].through ||
            !detail::same_disc(x[index].disc, y[index].disc) || x[index].drill != y[index].drill)
            return false;
    return true;
}

bool same_exits(const std::vector<KernelDetail::Exit>& x, const std::vector<KernelDetail::Exit>& y) {
    if (x.size() != y.size()) return false;
    for (std::size_t index = 0; index < x.size(); ++index)
        if (x[index].box != y[index].box || x[index].hull != y[index].hull || x[index].net != y[index].net ||
            !detail::same_disc(x[index].seat, y[index].seat) || x[index].inward != y[index].inward)
            return false;
    return true;
}

bool same_discs(const std::vector<Disc>& x, const std::vector<Disc>& y) {
    if (x.size() != y.size()) return false;
    for (std::size_t index = 0; index < x.size(); ++index)
        if (!detail::same_disc(x[index], y[index])) return false;
    return true;
}

bool has_odd_exit_pad(const Problem& problem, const KernelDetail::StaticIndex& index, std::size_t part, Face face,
                      const KernelDetail::Shape& shape) {
    const auto& nets = problem.parts[part].pad_nets;
    for (const KernelDetail::ExitPad& exit : index.exit_pads[problem.parts[part].footprint][face == Face::top ? 0 : 1]) {
        if (nets[exit.pad] == no_net ||
            std::all_of(exit.crowders.begin(), exit.crowders.end(),
                        [&](std::size_t other) { return nets[other] == nets[exit.pad]; }))
            continue;
        const Box& land = shape.lands[exit.pad].box;
        if ((land.x0 + land.x1) % 2 != 0 || (land.y0 + land.y1) % 2 != 0) return true;
    }
    return false;
}

bool has_odd_plug_path(const Part& item, Face face, Turn turn, const Box& gate) {
    const auto& plug = item.plug;
    if (!plug || plug->width <= 0) return false;
    const Point out = turned(plug->mouth_on(face), turn);
    const Nm sum = out.x != 0 ? gate.y0 + gate.y1 - plug->width : gate.x0 + gate.x1 - plug->width;
    return sum % 2 != 0;
}

void compute_proto_bounds(KernelDetail::ProtoShape& proto) {
    if (!proto.shape.via_sites.empty()) {
        const Point first = proto.shape.via_sites.front();
        Box vbound{first.x, first.y, first.x, first.y};
        for (const Point& at : proto.shape.via_sites) vbound = united(vbound, Box{at.x, at.y, at.x, at.y});
        proto.via_sites_bound = vbound;
    }
    if (!proto.shape.exits.empty()) {
        Box ebound = proto.shape.exits.front().hull;
        for (const KernelDetail::Exit& exit : proto.shape.exits) ebound = united(ebound, exit.hull);
        proto.exits_bound = ebound;
    }
}

void build_inward_exit(const Kernel& kernel, const KernelDetail::Shape& shape, const KernelDetail::ExitPad& exit,
                       const Box& land, Point out, Point centre, int net,
                       std::vector<KernelDetail::Exit>& exits) {
    const Rules& rules = kernel.problem().rules;
    const Nm pad_half_along = (out.x != 0 ? land.width() : land.height()) / 2;
    const Nm in_radius = rules.exit_via / 2;
    const Nm in_dist = pad_half_along + in_radius +
                       std::max(rules.copper_clearance, static_cast<Nm>(pad_mask_dam_nm.value));
    const Point in_centre{centre.x - out.x * in_dist, centre.y - out.y * in_dist};
    const Disc in_seat{in_centre, in_radius};
    const Box in_box = detail::seat_box(in_seat);
    bool clear = layout::inside(in_box, shape.body);
    for (std::size_t other_pad = 0; clear && other_pad < shape.lands.size(); ++other_pad) {
        if (other_pad == exit.pad) continue;
        const KernelDetail::Land& other_land = shape.lands[other_pad];
        clear = other_land.disc.radius > 0
                    ? gap_at_least(in_seat, other_land.disc, rules.copper_clearance)
                    : gap_at_least(other_land.box, in_seat, rules.copper_clearance);
    }
    if (clear && net != rules.via_net) {
        const Nm site_clear = std::max(rules.copper_clearance, rules.via_pad);
        const Nm hole_clear = rules.exit_drill > 0 ? rules.via_hole + (rules.exit_drill + 1) / 2 : Nm{0};
        for (const Point& site : shape.via_sites) {
            if (!detail::via_site_clears_seat(site, in_seat, site_clear, hole_clear)) {
                clear = false;
                break;
            }
        }
    }
    if (clear) exits.push_back({in_box, in_box, net, in_seat, true});
}

void shift_boxes(const std::vector<Box>& src, Point at, std::vector<Box>& dst) {
    const std::size_t count = src.size();
    if (count == 0) {
        dst.clear();
        return;
    }
    dst.resize(count);
    const Box* __restrict s = src.data();
    Box* __restrict d = dst.data();
    const Nm dx = at.x, dy = at.y;
    for (std::size_t index = 0; index < count; ++index)
        d[index] = {s[index].x0 + dx, s[index].y0 + dy, s[index].x1 + dx, s[index].y1 + dy};
}

void shift_discs(const std::vector<Disc>& src, Point at, std::vector<Disc>& dst) {
    const std::size_t count = src.size();
    if (count == 0) {
        dst.clear();
        return;
    }
    dst.resize(count);
    const Disc* __restrict s = src.data();
    Disc* __restrict d = dst.data();
    const Nm dx = at.x, dy = at.y;
    for (std::size_t index = 0; index < count; ++index)
        d[index] = {{s[index].centre.x + dx, s[index].centre.y + dy}, s[index].radius};
}

void shift_points(const std::vector<Point>& src, Point at, std::vector<Point>& dst) {
    const std::size_t count = src.size();
    if (count == 0) {
        dst.clear();
        return;
    }
    dst.resize(count);
    const Point* __restrict s = src.data();
    Point* __restrict d = dst.data();
    const Nm dx = at.x, dy = at.y;
    for (std::size_t index = 0; index < count; ++index)
        d[index] = {s[index].x + dx, s[index].y + dy};
}

void shift_lands(const std::vector<KernelDetail::Land>& src, Point at, std::vector<KernelDetail::Land>& dst) {
    const std::size_t count = src.size();
    if (count == 0) {
        dst.clear();
        return;
    }
    dst.resize(count);
    const KernelDetail::Land* __restrict s = src.data();
    KernelDetail::Land* __restrict d = dst.data();
    const Nm dx = at.x, dy = at.y;
    for (std::size_t index = 0; index < count; ++index) {
        const KernelDetail::Land& item = s[index];
        d[index] = {{item.box.x0 + dx, item.box.y0 + dy, item.box.x1 + dx, item.box.y1 + dy},
                    item.net, item.through,
                    {{item.disc.centre.x + dx, item.disc.centre.y + dy}, item.disc.radius}, item.drill};
    }
}

void shift_exits(const std::vector<KernelDetail::Exit>& src, Point at, std::vector<KernelDetail::Exit>& dst) {
    const std::size_t count = src.size();
    if (count == 0) {
        dst.clear();
        return;
    }
    dst.resize(count);
    const KernelDetail::Exit* __restrict s = src.data();
    KernelDetail::Exit* __restrict d = dst.data();
    const Nm dx = at.x, dy = at.y;
    for (std::size_t index = 0; index < count; ++index) {
        const KernelDetail::Exit& item = s[index];
        d[index] = {{item.box.x0 + dx, item.box.y0 + dy, item.box.x1 + dx, item.box.y1 + dy},
                    {item.hull.x0 + dx, item.hull.y0 + dy, item.hull.x1 + dx, item.hull.y1 + dy},
                    item.net,
                    {{item.seat.centre.x + dx, item.seat.centre.y + dy}, item.seat.radius}, item.inward};
    }
}

KernelDetail::ExitPad analyze_exit_pad(const Variant& variant, const Rules& rules, const std::vector<std::size_t>& flat,
                                       std::size_t pad, Nm across, Nm down) {
    const Box box = variant.pads[pad].copper();
    const Nm wide = box.x1 - box.x0, tall = box.y1 - box.y0;
    const Nm count = static_cast<Nm>(variant.pads.size());
    std::vector<std::size_t> crowders;
    for (const std::size_t other : flat)
        if (other != pad && !gap_at_least(box, variant.pads[other].copper(), rules.exit_crowd))
            crowders.push_back(other);
    if (crowders.empty()) return {};
    const Nm sign = (wide > tall ? (box.x0 + box.x1) * count >= across : (box.y0 + box.y1) * count >= down) ? 1 : -1;
    const Point out = wide > tall ? Point{sign, 0} : Point{0, sign};
    Nm pitch = std::numeric_limits<Nm>::max();
    bool has_pos_crowder = false, has_neg_crowder = false;
    const Point perp{-out.y, out.x};
    for (const std::size_t other : crowders) {
        const Box near = variant.pads[other].copper();
        const Nm along = out.x != 0 ? std::abs((near.x0 + near.x1) - (box.x0 + box.x1)) / 2
                                    : std::abs((near.y0 + near.y1) - (box.y0 + box.y1)) / 2;
        const Nm across_row = out.x != 0 ? std::abs((near.y0 + near.y1) - (box.y0 + box.y1)) / 2
                                         : std::abs((near.x0 + near.x1) - (box.x0 + box.x1)) / 2;
        if (along * 2 < (out.x != 0 ? wide : tall) && across_row > 0) pitch = std::min(pitch, across_row);
        const Nm offset = ((near.x0 + near.x1) - (box.x0 + box.x1)) * perp.x +
                          ((near.y0 + near.y1) - (box.y0 + box.y1)) * perp.y;
        if (offset > 0) has_pos_crowder = true;
        if (offset < 0) has_neg_crowder = true;
    }
    const Box behind = out.x > 0   ? Box{box.x0 - rules.exit_reach, box.y0, box.x0, box.y1}
                       : out.x < 0 ? Box{box.x1, box.y0, box.x1 + rules.exit_reach, box.y1}
                       : out.y > 0 ? Box{box.x0, box.y0 - rules.exit_reach, box.x1, box.y0}
                                   : Box{box.x0, box.y1, box.x1, box.y1 + rules.exit_reach};
    bool shut = false;
    for (std::size_t other = 0; other < variant.pads.size() && !shut; ++other)
        shut = other != pad && overlaps(variant.pads[other].copper(), behind);
    return {pad, out, std::move(crowders), shut, pitch == std::numeric_limits<Nm>::max() ? 0 : pitch,
            has_pos_crowder && has_neg_crowder};
}

}

namespace detail {

bool variant_is_true_2d_bga(const Variant& variant) {
    if (static_cast<double>(variant.pads.size()) < bga_min_pads.value) return false;
    std::vector<SmdPadNm> pads;
    pads.reserve(variant.pads.size());
    for (const PadShape& pad : variant.pads) {
        if (pad.through) return false;
        if (pad.name.empty()) continue;
        const Box copper = pad.copper();
        pads.push_back({pad.name, static_cast<double>(pad.centre.x), static_cast<double>(pad.centre.y),
                        static_cast<double>(std::max(copper.width(), copper.height()))});
    }
    if (static_cast<double>(pads.size()) < bga_min_pads.value) return false;
    double x0 = pads.front().cx, x1 = x0, y0 = pads.front().cy, y1 = y0;
    for (const SmdPadNm& p : pads) {
        x0 = std::min(x0, p.cx);
        x1 = std::max(x1, p.cx);
        y0 = std::min(y0, p.cy);
        y1 = std::max(y1, p.cy);
    }
    std::size_t raw_interior = 0;
    for (const SmdPadNm& p : pads) {
        if (p.span <= bga_max_interior_pad_nm.value && p.cx > x0 && p.cx < x1 && p.cy > y0 && p.cy < y1)
            ++raw_interior;
    }
    if (static_cast<double>(raw_interior) < bga_min_interior_names.value) return false;
    const double pitch = modal_variant_pitch_nm(pads);
    if (pitch <= bga_coincident_pad_eps_nm.value || pitch > bga_max_pitch_nm.value) return false;
    const double inset = bga_perimeter_inset_factor.value * pitch;
    std::vector<std::string_view> interior_names;
    for (const SmdPadNm& p : pads) {
        if (p.span <= bga_max_interior_pad_nm.value &&
            p.cx > x0 + inset && p.cx < x1 - inset && p.cy > y0 + inset && p.cy < y1 - inset)
            interior_names.push_back(p.name);
    }
    std::sort(interior_names.begin(), interior_names.end());
    interior_names.erase(std::unique(interior_names.begin(), interior_names.end()), interior_names.end());
    return static_cast<double>(interior_names.size()) >= bga_min_interior_names.value;
}

bool via_site_clears_seat(const Point& site, const Disc& seat, Nm pad_clear, Nm hole_clear) {
    const Box site_box{site.x, site.y, site.x, site.y};
    if (!gap_at_least(site_box, seat, pad_clear)) return false;
    return hole_clear <= 0 ||
           gap_at_least(site_box, Box{seat.centre.x, seat.centre.y, seat.centre.x, seat.centre.y}, hole_clear);
}

void append_via_sites(const Part& item, std::optional<bool> mirror, const Pose& pose, std::vector<Point>& out) {
    const bool flipped = pose.face != item.via_face;
    const bool across_x = flipped && *mirror;
    for (const Point& site : item.via_sites) {
        const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
        out.push_back(placed(local, pose.at, pose.turn));
    }
}

}

void KernelDetail::fill_shape_geometry(const Part& item, const Variant& variant, const Pose& pose, Shape& shape) {
    shape.gate = placed(variant.gate_box, pose.at, pose.turn);
    shape.body = placed(variant.body_box, pose.at, pose.turn);
    shape.bound = shape.gate;
    shape.court_bound = {};
    const std::array<Point, edge_count> sides{Point{0, -1}, Point{0, 1}, Point{-1, 0}, Point{1, 0}};
    const auto& escape = item.escape_on(pose.face);
    for (std::size_t side = 0; side < edge_count; ++side) {
        if (!escape[side]) continue;
        const Point out = turned(sides[side], pose.turn);
        shape.escape[out.y < 0   ? detail::north_slot
                     : out.y > 0 ? detail::south_slot
                     : out.x < 0 ? detail::west_slot
                                 : detail::east_slot] = true;
    }
    bool has_court = false;
    shape.courts.reserve(variant.court_boxes.size());
    for (const auto& box : variant.court_boxes) {
        const Box placed_box = placed(box, pose.at, pose.turn);
        shape.courts.push_back(placed_box);
        shape.court_bound = has_court ? united(shape.court_bound, placed_box) : placed_box;
        has_court = true;
    }
    shape.discs.reserve(variant.court_discs.size());
    for (const auto& disc : variant.court_discs) {
        const Disc placed_disc = placed(disc, pose.at, pose.turn);
        shape.discs.push_back(placed_disc);
        const Box disc_box = detail::seat_box(placed_disc);
        shape.court_bound = has_court ? united(shape.court_bound, disc_box) : disc_box;
        has_court = true;
    }
}

void KernelDetail::fill_shape_lands(const Problem& problem, std::size_t part, const Variant& variant, const Pose& pose,
                                    Shape& shape) {
    const Part& item = problem.parts[part];
    const auto& nets = item.pad_nets;
    shape.lands.reserve(variant.pads.size());
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const Box box = placed(variant.pads[pad].copper(), pose.at, pose.turn);
        shape.lands.push_back({box, nets[pad], variant.pads[pad].through,
                               {placed(variant.pads[pad].centre, pose.at, pose.turn), variant.pads[pad].radius},
                               variant.pads[pad].drill});
        if (variant.pads[pad].through) shape.holes.push_back(box);
    }
    if (detail::ep_candidate(item)) {
        const Nm span = static_cast<Nm>(constants::ep_vip_min_span.value);
        for (const Land& land : shape.lands)
            if (!land.through && land.net != no_net &&
                problem.nets[static_cast<std::size_t>(land.net)].category == Category::plane &&
                land.box.width() >= span && land.box.height() >= span)
                shape.ep_pads.push_back(land.box);
    }
    if (!item.fixed && item.thermal_hot) {
        const Nm span = static_cast<Nm>(constants::hot_power_pad_min_span.value);
        for (const Land& land : shape.lands)
            if (!land.through && land.box.width() >= span && land.box.height() >= span)
                shape.hot_power_pads.push_back(land.box);
    }
}

void KernelDetail::fill_shape_exits(const Kernel& kernel, std::size_t part, const Pose& pose, Shape& shape) {
    const Part& item = kernel.problem_.parts[part];
    if (item.module && !kernel.board_.module_body) return;
    const auto& nets = item.pad_nets;
    const Rules& rules = kernel.problem_.rules;
    for (const ExitPad& exit : kernel.index_->exit_pads[item.footprint][pose.face == Face::top ? 0 : 1]) {
        if (nets[exit.pad] == no_net ||
            std::all_of(exit.crowders.begin(), exit.crowders.end(),
                        [&](std::size_t other) { return nets[other] == nets[exit.pad]; }))
            continue;
        const Box land = shape.lands[exit.pad].box;
        const Point out = turned(exit.out, pose.turn);
        const Nm half = exit.shut ? std::max(rules.exit_width, rules.exit_via) / 2 : rules.exit_width / 2;
        const Point centre{(land.x0 + land.x1) / 2, (land.y0 + land.y1) / 2};
        const Nm length = std::max(land.x1 - land.x0, land.y1 - land.y0) / 2 +
                          (exit.shut && exit.pitch > 0 ? kernel.fan_depth(exit.pitch) : rules.exit_reach + half);
        const Point end{centre.x + out.x * length, centre.y + out.y * length};
        const Nm across_x = out.x == 0 ? half : 0, across_y = out.y == 0 ? half : 0;
        const Disc seat{{centre.x + out.x * (length - half), centre.y + out.y * (length - half)}, rules.exit_via / 2};
        const Box exit_box{std::min(centre.x, end.x) - across_x, std::min(centre.y, end.y) - across_y,
                           std::max(centre.x, end.x) + across_x, std::max(centre.y, end.y) + across_y};
        shape.exits.push_back({exit_box, united(exit_box, detail::seat_box(seat)), nets[exit.pad], seat, false});
        if (exit.flanked && !exit.shut && rules.exit_via > 0)
            build_inward_exit(kernel, shape, exit, land, out, centre, nets[exit.pad], shape.exits);
    }
}

void KernelDetail::fill_shape_tail(const Problem& problem, std::size_t part, const Variant& variant, const Pose& pose,
                                   Shape& shape) {
    shape.named.reserve(variant.name_boxes.size());
    for (const auto& box : variant.name_boxes) shape.named.push_back(placed(box, pose.at, pose.turn));
    if (variant.pad_hull) {
        shape.pads = placed(*variant.pad_hull, pose.at, pose.turn);
        shape.bound = united(shape.bound, *shape.pads);
    }
    shape.lane = shape.bound;
    for (const Exit& exit : shape.exits) shape.lane = united(shape.lane, exit.hull);
    if (const auto& plug = problem.parts[part].plug) {
        const Point out = turned(plug->mouth_on(pose.face), pose.turn);
        shape.plug = path_ahead(shape.gate, static_cast<int>(out.x), static_cast<int>(out.y), plug->depth, plug->width);
    }
}

bool Kernel::same_shape(const Shape& a, const Shape& b) {
    return a.gate == b.gate && a.body == b.body && a.bound == b.bound && a.court_bound == b.court_bound &&
           same_exits(a.exits, b.exits) && a.lane == b.lane && a.escape == b.escape &&
           same_lands(a.lands, b.lands) && a.named == b.named && a.courts == b.courts && a.holes == b.holes &&
           a.ep_pads == b.ep_pads && a.hot_power_pads == b.hot_power_pads && same_discs(a.discs, b.discs) &&
           a.pads == b.pads && a.plug == b.plug && a.via_sites == b.via_sites &&
           (a.via_sites.empty() || a.via_field == b.via_field);
}

bool Kernel::court_bounds_overlap(const Shape& a, const Shape& b) {
    if ((a.courts.empty() && a.discs.empty()) || (b.courts.empty() && b.discs.empty())) return false;
    return a.court_bound.x0 < b.court_bound.x1 && b.court_bound.x0 < a.court_bound.x1 &&
           a.court_bound.y0 < b.court_bound.y1 && b.court_bound.y0 < a.court_bound.y1;
}

Kernel::Shape Kernel::shape_of(std::size_t part, const Pose& pose) const {
    Shape shape;
    fill_shape(part, pose, shape);
    return shape;
}

const Kernel::ProtoShape& Kernel::proto_of(std::size_t part, Face face, Turn turn) const {
    const std::size_t slot_idx =
        (part * 2 + (face == Face::top ? std::size_t{0} : std::size_t{1})) * static_cast<std::size_t>(turn_count) +
        static_cast<std::size_t>(turn);
    ProtoSlot& slot = proto_cache_->slots[slot_idx];
    if (!slot.ready.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(proto_cache_->mu);
        if (!slot.ready.load(std::memory_order_relaxed)) {
            ProtoShape& proto = slot.proto;
            fill_shape_exact(part, Pose{Point{0, 0}, turn, face}, proto.shape);
            proto.has_odd_exit = has_odd_exit_pad(problem_, *index_, part, face, proto.shape);
            proto.has_odd_plug = has_odd_plug_path(problem_.parts[part], face, turn, proto.shape.gate);
            compute_proto_bounds(proto);
            slot.ready.store(true, std::memory_order_release);
        }
    }
    return slot.proto;
}

void Kernel::fill_shape_exact(std::size_t part, const Pose& pose, Shape& shape) const {
    const Part& item = problem_.parts[part];
    const Variant& variant = problem_.footprints[item.footprint].on(pose.face);
    shape.exits.clear();
    shape.escape = {};
    shape.lands.clear();
    shape.named.clear();
    shape.courts.clear();
    shape.holes.clear();
    shape.ep_pads.clear();
    shape.hot_power_pads.clear();
    shape.discs.clear();
    shape.pads.reset();
    shape.plug.reset();
    shape.via_sites.clear();
    shape.via_field = {};
    KernelDetail::fill_shape_geometry(item, variant, pose, shape);
    KernelDetail::fill_shape_lands(problem_, part, variant, pose, shape);
    if (!item.via_sites.empty() && (pose.face == item.via_face || index_->footprint_mirrors[item.footprint].has_value())) {
        detail::append_via_sites(item, index_->footprint_mirrors[item.footprint], pose, shape.via_sites);
        Box field{pose.at.x, pose.at.y, pose.at.x, pose.at.y};
        for (const Point& at : shape.via_sites) field = united(field, Box{at.x, at.y, at.x, at.y});
        shape.via_field = field;
    }
    KernelDetail::fill_shape_exits(*this, part, pose, shape);
    KernelDetail::fill_shape_tail(problem_, part, variant, pose, shape);
}

void Kernel::fill_shape(std::size_t part, const Pose& pose, Shape& shape) const {
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    const Point at = pose.at;
    const Shape& base = proto.shape;
    shape.gate = shifted(base.gate, at);
    shape.body = shifted(base.body, at);
    shape.bound = shifted(base.bound, at);
    shape.court_bound = shifted(base.court_bound, at);
    shape.escape = base.escape;
    shift_boxes(base.courts, at, shape.courts);
    shift_discs(base.discs, at, shape.discs);
    shift_lands(base.lands, at, shape.lands);
    shift_boxes(base.holes, at, shape.holes);
    shift_boxes(base.ep_pads, at, shape.ep_pads);
    shift_boxes(base.hot_power_pads, at, shape.hot_power_pads);
    shift_points(base.via_sites, at, shape.via_sites);
    shape.via_field = shifted(base.via_field, at);
    if (proto.has_odd_exit && (at.x != 0 || at.y != 0)) {
        shape.exits.clear();
        shape.exits.reserve(base.exits.size());
        KernelDetail::fill_shape_exits(*this, part, pose, shape);
        shape.lane = shape.bound;
        for (const Exit& exit : shape.exits) shape.lane = united(shape.lane, exit.hull);
    } else {
        shape.lane = shifted(base.lane, at);
        shift_exits(base.exits, at, shape.exits);
    }
    shift_boxes(base.named, at, shape.named);
    if (base.pads) shape.pads = shifted(*base.pads, at);
    else shape.pads.reset();
    if (base.plug) {
        if (proto.has_odd_plug && (at.x != 0 || at.y != 0)) {
            const auto& plug = problem_.parts[part].plug;
            const Point out = turned(plug->mouth_on(pose.face), pose.turn);
            shape.plug = path_ahead(shape.gate, static_cast<int>(out.x), static_cast<int>(out.y),
                                    plug->depth, plug->width);
        } else {
            shape.plug = shifted(*base.plug, at);
        }
    } else {
        shape.plug.reset();
    }
}

Nm Kernel::fan_depth(Nm pitch) const {
    const Rules& rules = problem_.rules;
    const double via = static_cast<double>(rules.exit_via);
    const double gap = static_cast<double>((rules.exit_crowd - rules.exit_width) / 2);
    const double track = static_cast<double>(rules.exit_width);
    const double step = static_cast<double>(pitch);
    if (step <= 0) throw LayoutError("layout: a row of crowded pins has no pitch to fan its vias out over");
    if (step <= track + gap)
        throw LayoutError("layout: no number of via rows fans out pins at a " + std::to_string(to_mm(pitch)) +
                          " mm pitch, as each row adds a track and its gap between two vias of a row");
    std::size_t rows = 1;
    while (static_cast<double>(rows) * step < via + gap + static_cast<double>(rows - 1) * (track + gap)) ++rows;
    if (rows > 1 && step < via / 2 + gap + track / 2)
        throw LayoutError("layout: a track cannot pass a via of the neighbouring pin at a " +
                          std::to_string(to_mm(pitch)) + " mm pitch");
    const double first = gap + via / 2;
    const double offset = rows > 1 ? std::sqrt(std::max(0.0, (via + gap) * (via + gap) - step * step)) : 0.0;
    return static_cast<Nm>(std::ceil(first + static_cast<double>(rows - 1) * offset + via / 2));
}

std::vector<Kernel::ExitPad> Kernel::exit_pads_of(const Variant& variant) const {
    std::vector<ExitPad> found;
    const Rules& rules = problem_.rules;
    if (rules.exit_reach <= 0) return found;
    std::vector<std::size_t> flat;
    Nm across = 0, down = 0;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const Box box = variant.pads[pad].copper();
        across += box.x0 + box.x1;
        down += box.y0 + box.y1;
        if (!variant.pads[pad].through) flat.push_back(pad);
    }
    if (flat.size() < rules.exit_pins) return found;
    for (const std::size_t pad : flat) {
        const Box box = variant.pads[pad].copper();
        if (box.x1 - box.x0 == box.y1 - box.y0) continue;
        ExitPad entry = analyze_exit_pad(variant, rules, flat, pad, across, down);
        if (!entry.crowders.empty()) found.push_back(std::move(entry));
    }
    return found;
}

}
