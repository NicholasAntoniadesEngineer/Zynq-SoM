#include "floorplan_pack_internal.hpp"
#include "schgen/layout_kernel.hpp"

namespace schgen::floorplan_detail::pack_detail {
namespace {

constexpr NamedConstant bga_pair_shadow_weight{
    "bga_pair_shadow_weight", 10.0, "weight", "policy",
    "conflict weight multiplier penalizing opposite-face overlap between two fine-pitch array footprints"};
constexpr NamedConstant daughter_face_balance_slack{
    "daughter_face_balance_slack", 100.0, "mm2", "policy",
    "face-area balance slack within which cross-subsystem airwire length governs daughter shape selection"};
constexpr NamedConstant daughter_shape_area_ratio{
    "daughter_shape_area_ratio", 1.15, "ratio", "policy",
    "maximum bounding-box area ratio over the most compact feasible daughter shape candidate"};
constexpr NamedConstant daughter_halo_load_weight{
    "daughter_halo_load_weight", 0.5, "ratio", "policy",
    "fraction of component fanout halo included in daughter face-area load accounting"};
constexpr NamedConstant daughter_edge_setback_mm{
    "daughter_edge_setback_mm", 0.30, "mm", "policy",
    "board-edge zone origin setback on fixed-outline daughter boards preserving Stage-3 board-edge clearance with internal zone margin"};
constexpr NamedConstant daughter_fiducial_inset_mm{
    "daughter_fiducial_inset_mm", 4.5, "mm", "physical",
    "board-edge center inset of fixed top-face optical fiducials on fixed-outline daughter boards"};
constexpr NamedConstant daughter_fiducial_half_mm{
    "daughter_fiducial_half_mm", 1.25, "mm", "physical",
    "courtyard half-extent of fixed top-face optical fiducials guarding opposite-face exposed pads and thermal pours"};
constexpr NamedConstant daughter_jack_exit_margin_mm{
    "daughter_jack_exit_margin_mm", 0.48, "mm", "physical",
    "escape-via clearance grown around bottom mezzanine connector pad hulls to keep opposite-face multi-pin escape vias clear of connector pads"};
constexpr NamedConstant daughter_jack_diff_pad_mm{
    "daughter_jack_diff_pad_mm", 0.25, "mm", "physical",
    "courtyard overhang beyond mezzanine connector pad hull included in opposite-face differential-pair gap clearance"};
constexpr NamedConstant daughter_array_peak_axis_weight_mm{
    "daughter_array_peak_axis_weight_mm", 25.0, "mm", "policy",
    "wirelength-equivalent penalty per crossing in the dominant E-W or N-S die axis during daughter-bay array orientation scoring"};
constexpr NamedConstant daughter_array_signal_pin_cap{
    "daughter_array_signal_pin_cap", 8, "pins", "policy",
    "maximum net pin count included in external signal wirelength and die-axis crossing scoring for daughter-bay arrays"};
constexpr NamedConstant daughter_face_anchor_half{
    "daughter_face_anchor_half", 0.5, "ratio", "policy",
    "half-span factor positioning unplaced sheet face anchors at board-edge midpoints during array orientation scoring"};
[[maybe_unused]] constexpr std::array floorplan_pack_seat_local_registry{
    bga_pair_shadow_weight, daughter_face_balance_slack, daughter_shape_area_ratio,
    daughter_halo_load_weight, daughter_edge_setback_mm,
    daughter_fiducial_inset_mm, daughter_fiducial_half_mm,
    daughter_jack_exit_margin_mm, daughter_jack_diff_pad_mm,
    daughter_array_peak_axis_weight_mm, daughter_array_signal_pin_cap,
    daughter_face_anchor_half};

enum class OccShadowBit {
    top, bottom,
    bga_top, bga_bot, mp_top, mp_bot, ep_top, ep_bot,
    emi_top, emi_bot, ic_top, ic_bot, sens_top, sens_bot,
    xtal_top, xtal_bot, pour_top, pour_bot, mpc_top, mpc_bot,
    diff_j_top
};

constexpr int occ_bit(OccShadowBit b) { return occ_top << static_cast<int>(b); }

struct DaughterGuardFlags {
    bool has_emi = false;
    bool has_sens = false;
    bool has_xtal = false;
    bool has_ic = false;
    bool has_pour = false;
    bool has_ep = false;
    bool has_ep_top = false;
    bool has_bga_top = false;
    bool has_bga_bot = false;
    bool has_multipin_top = false;
    bool has_multipin_bot = false;
    std::set<std::size_t> diff_jack_indices;
};

double boxes_overlap_area(const std::vector<Box4>& a, double ax, double ay,
                          const std::vector<Box4>& b, double bx, double by,
                          double pad = 0.0);
double ep_comps_overlap_area(const std::vector<Box4>& eps, double ex, double ey,
                             const std::vector<Comp>& comps, double cx, double cy, int mask);

double daughter_self_conflict(const Shape& s) {
    double ov = 0.0;
    ov += ep_comps_overlap_area(s.ep_top, 0.0, 0.0, s.comps, 0.0, 0.0, occ_bottom);
    ov += ep_comps_overlap_area(s.ep_bot, 0.0, 0.0, s.comps, 0.0, 0.0, occ_top);
    ov += boxes_overlap_area(s.emi_top, 0.0, 0.0, s.ic_bot, 0.0, 0.0);
    ov += boxes_overlap_area(s.emi_bot, 0.0, 0.0, s.ic_top, 0.0, 0.0);
    ov += boxes_overlap_area(s.xtal_top, 0.0, 0.0, s.ic_bot, 0.0, 0.0);
    ov += boxes_overlap_area(s.xtal_bot, 0.0, 0.0, s.ic_top, 0.0, 0.0);
    return ov;
}

std::vector<SeatShapeCand> build_shape_candidates(
    PackContext& ctx, const FloorplanBlock& b,
    const std::vector<Shape>& variants, FloorplanPoint a,
    const FloorplanBlock* evicted, bool& monolith) {
    (void)a;
    Engine& eng = ctx.engine;
    std::vector<SeatShapeCand> cands;
    const auto restricted = eng.owned_shape_choices.find(b.name);
    const auto replay = eng.shape_replay_choices.find(b.name);
    const bool first_choice = replay != eng.shape_replay_choices.end() &&
                              ctx.initial_shape_choices.insert(b.name).second;
    for (std::size_t k = 0; k < variants.size(); ++k) {
        if (restricted != eng.owned_shape_choices.end() && static_cast<int>(k) != restricted->second) continue;
        if (first_choice && replay != eng.shape_replay_choices.end() && static_cast<int>(k) != replay->second) continue;
        const auto& s = variants[k];
        if (eng.in.experiment && eng.in.experiment->require_bottom_sheets.count(b.name) && s.side != "bottom") continue;
        if (ctx.has_stitch_monolith(s.comps)) monolith = true;
        auto win = std::make_tuple(-ctx.bw, 2 * ctx.bw, -ctx.bh, 2 * ctx.bh);
        if (evicted)
            win = evict_window(evicted->x, evicted->y, evicted->w, evicted->h,
                               evicted->fanout_reach, evicted->fanout_inset,
                               map_get(ctx.chosen, evicted->name),
                               s.w, s.h, s.reach, s.inset, s.comps, ctx.pack_clear);
        ctx.near_domain(b, static_cast<int>(k), win);
        if (eng.in.project.daughter_mode) {
            const double m = daughter_edge_setback_mm.value;
            std::get<0>(win) = std::max(std::get<0>(win), m);
            std::get<1>(win) = std::min(std::get<1>(win), ctx.bw - s.w - m);
            std::get<2>(win) = std::max(std::get<2>(win), m);
            std::get<3>(win) = std::min(std::get<3>(win), ctx.bh - s.h - m);
        }
        cands.push_back({static_cast<int>(k), s.w, s.h, s.reach, s.inset,
                         eng.reservation_mask(b.name, static_cast<int>(k), s.side),
                         s.side, s.comps, std::get<0>(win), std::get<1>(win),
                         std::get<2>(win), std::get<3>(win)});
    }
    return cands;
}

double daughter_stitch_overlap_penalty(const Engine& eng, const std::vector<Comp>& comps,
                                       const SeatShapeHit& h) {
    double ov = 0;
    for (const auto& c : comps) {
        if (c.w < 8. || c.h < 8.) continue;
        const double cx0 = h.x + c.dx, cy0 = h.y + c.dy;
        const double cx1 = cx0 + c.w, cy1 = cy0 + c.h;
        for (const auto& j : eng.in.som.js) {
            const double jx0 = eng.plan.som_x + j.x - j.w / 2. - 2.0;
            const double jy0 = eng.plan.som_y + j.y - j.h / 2. - 2.0;
            const double jx1 = eng.plan.som_x + j.x + j.w / 2. + 2.0;
            const double jy1 = eng.plan.som_y + j.y + j.h / 2. + 2.0;
            const double ix = std::max(0., std::min(cx1, jx1) - std::max(cx0, jx0));
            const double iy = std::max(0., std::min(cy1, jy1) - std::max(cy0, jy0));
            ov += ix * iy;
        }
    }
    return ov;
}

std::pair<double, double> shape_face_loads(const std::vector<Comp>& comps) {
    double top = 0.0, bot = 0.0;
    const double hw = daughter_halo_load_weight.value;
    for (const auto& c : comps) {
        const double ew = c.w + hw * (c.reach.w + c.reach.e);
        const double eh = c.h + hw * (c.reach.n + c.reach.s);
        const double area = ew * eh;
        if ((c.mask & occ_top) != 0) top += area;
        if ((c.mask & occ_bottom) != 0) bot += area;
    }
    return {top, bot};
}

double boxes_overlap_area(const std::vector<Box4>& a, double ax, double ay,
                          const std::vector<Box4>& b, double bx, double by,
                          double pad) {
    double area = 0.0;
    for (const auto& u : a)
        for (const auto& v : b) {
            const double ix = std::max(0.0, std::min(ax + u.x1 + pad, bx + v.x1) - std::max(ax + u.x0 - pad, bx + v.x0));
            const double iy = std::max(0.0, std::min(ay + u.y1 + pad, by + v.y1) - std::max(ay + u.y0 - pad, by + v.y0));
            area += ix * iy;
        }
    return area;
}

double ep_comps_overlap_area(const std::vector<Box4>& eps, double ex, double ey,
                             const std::vector<Comp>& comps, double cx, double cy, int mask) {
    double area = 0.0;
    for (const auto& u : eps)
        for (const auto& c : comps) {
            if ((c.mask & mask) == 0) continue;
            const double ix = std::max(0.0, std::min(ex + u.x1, cx + c.dx + c.w) - std::max(ex + u.x0, cx + c.dx));
            const double iy = std::max(0.0, std::min(ey + u.y1, cy + c.dy + c.h) - std::max(ey + u.y0, cy + c.dy));
            area += ix * iy;
        }
    return area;
}

double daughter_pair_conflict(const Shape& a, double ax, double ay,
                              const Shape& b, double bx, double by, double emi_fringe) {
    double ov = 0.0;
    ov += boxes_overlap_area(a.emi_top, ax, ay, b.ic_bot, bx, by);
    ov += boxes_overlap_area(a.emi_bot, ax, ay, b.ic_top, bx, by);
    ov += boxes_overlap_area(a.ic_top, ax, ay, b.emi_bot, bx, by);
    ov += boxes_overlap_area(a.ic_bot, ax, ay, b.emi_top, bx, by);
    ov += boxes_overlap_area(a.emi_top, ax, ay, b.sens_top, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.emi_top, ax, ay, b.sens_bot, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.emi_bot, ax, ay, b.sens_top, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.emi_bot, ax, ay, b.sens_bot, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.sens_top, ax, ay, b.emi_top, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.sens_top, ax, ay, b.emi_bot, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.sens_bot, ax, ay, b.emi_top, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.sens_bot, ax, ay, b.emi_bot, bx, by, emi_fringe);
    ov += boxes_overlap_area(a.xtal_top, ax, ay, b.ic_bot, bx, by);
    ov += boxes_overlap_area(a.xtal_bot, ax, ay, b.ic_top, bx, by);
    ov += boxes_overlap_area(a.ic_top, ax, ay, b.xtal_bot, bx, by);
    ov += boxes_overlap_area(a.ic_bot, ax, ay, b.xtal_top, bx, by);
    ov += ep_comps_overlap_area(a.ep_top, ax, ay, b.comps, bx, by, occ_bottom);
    ov += ep_comps_overlap_area(a.ep_bot, ax, ay, b.comps, bx, by, occ_top);
    ov += ep_comps_overlap_area(b.ep_top, bx, by, a.comps, ax, ay, occ_bottom);
    ov += ep_comps_overlap_area(b.ep_bot, bx, by, a.comps, ax, ay, occ_top);
    ov += ep_comps_overlap_area(a.pour_top, ax, ay, b.comps, bx, by, occ_bottom);
    ov += ep_comps_overlap_area(a.pour_bot, ax, ay, b.comps, bx, by, occ_top);
    ov += ep_comps_overlap_area(b.pour_top, bx, by, a.comps, ax, ay, occ_bottom);
    ov += ep_comps_overlap_area(b.pour_bot, bx, by, a.comps, ax, ay, occ_top);
    ov += boxes_overlap_area(a.bga_shadow_top, ax, ay, b.multipin_bot, bx, by);
    ov += boxes_overlap_area(a.bga_shadow_bot, ax, ay, b.multipin_top, bx, by);
    ov += boxes_overlap_area(b.bga_shadow_top, bx, by, a.multipin_bot, ax, ay);
    ov += boxes_overlap_area(b.bga_shadow_bot, bx, by, a.multipin_top, ax, ay);
    ov += bga_pair_shadow_weight.value *
          (boxes_overlap_area(a.bga_shadow_top, ax, ay, b.bga_shadow_bot, bx, by) +
           boxes_overlap_area(a.bga_shadow_bot, ax, ay, b.bga_shadow_top, bx, by));
    return ov;
}

double daughter_conn_conflict(const Engine& eng, const Shape& s, double x, double y, double conn_fringe) {
    double ov = 0.0;
    if (s.emi_top.empty() && s.emi_bot.empty() && s.ep_top.empty() && s.ep_bot.empty() &&
        s.pour_top.empty() && s.pour_bot.empty() && s.bga_shadow_top.empty() &&
        s.multipin_top.empty() && s.diff_jack_top.empty())
        return ov;
    for (const auto& ec : eng.daughter_escape_corridors) {
        const Box4 jb{eng.plan.som_x + ec.x0, eng.plan.som_y + ec.y0,
                      eng.plan.som_x + ec.x1, eng.plan.som_y + ec.y1};
        ov += boxes_overlap_area(s.emi_top, x, y, {jb}, 0.0, 0.0, conn_fringe);
        ov += boxes_overlap_area(s.emi_bot, x, y, {jb}, 0.0, 0.0, conn_fringe);
        ov += boxes_overlap_area(s.ep_top, x, y, {jb}, 0.0, 0.0);
        ov += boxes_overlap_area(s.pour_top, x, y, {jb}, 0.0, 0.0);
        ov += boxes_overlap_area(s.ep_bot, x, y, {jb}, 0.0, 0.0);
        ov += boxes_overlap_area(s.pour_bot, x, y, {jb}, 0.0, 0.0);
    }
    if (!s.ep_bot.empty() || !s.pour_bot.empty() || !s.ep_top.empty() || !s.pour_top.empty()) {
        for (const auto& j : eng.plan.som.js) {
            const Box4 jb{eng.plan.som_x + j.x - j.w / 2.0, eng.plan.som_y + j.y - j.h / 2.0,
                          eng.plan.som_x + j.x + j.w / 2.0, eng.plan.som_y + j.y + j.h / 2.0};
            for (const auto* boxes : {&s.ep_bot, &s.pour_bot, &s.ep_top, &s.pour_top})
                ov += boxes_overlap_area(*boxes, x, y, {jb}, 0.0, 0.0);
        }
    }
    if (!s.bga_shadow_top.empty() || !s.multipin_top.empty()) {
        const double exit_m = daughter_jack_exit_margin_mm.value;
        for (const auto& j : eng.plan.som.js) {
            const Box4 jb{eng.plan.som_x + j.x - j.w / 2.0, eng.plan.som_y + j.y - j.h / 2.0,
                          eng.plan.som_x + j.x + j.w / 2.0, eng.plan.som_y + j.y + j.h / 2.0};
            ov += boxes_overlap_area(s.bga_shadow_top, x, y, {jb}, 0.0, 0.0);
            ov += boxes_overlap_area(s.multipin_top, x, y, {jb}, 0.0, 0.0, exit_m);
        }
    }
    if (!s.diff_jack_top.empty()) {
        const double diff_gap =
            layout::constants::diff_opposite_face_gap.value / layout::constants::nano_scale.value +
            daughter_jack_diff_pad_mm.value;
        for (const auto& [rb, ji] : s.diff_jack_top) {
            if (ji < eng.plan.som.js.size()) {
                const auto& j = eng.plan.som.js[ji];
                const Box4 jb{eng.plan.som_x + j.x - j.w / 2.0, eng.plan.som_y + j.y - j.h / 2.0,
                              eng.plan.som_x + j.x + j.w / 2.0, eng.plan.som_y + j.y + j.h / 2.0};
                ov += boxes_overlap_area({rb}, x, y, {jb}, 0.0, 0.0, diff_gap);
            }
        }
    }
    if (!s.ep_bot.empty() || !s.pour_bot.empty()) {
        const double fi = daughter_fiducial_inset_mm.value;
        const double fh = daughter_fiducial_half_mm.value;
        for (const auto& fp : {FloorplanPoint{fi, fi},
                               FloorplanPoint{eng.plan.board_w - fi, eng.plan.board_h - fi},
                               FloorplanPoint{fi, eng.plan.board_h - fi}}) {
            const Box4 fb{fp.first - fh, fp.second - fh, fp.first + fh, fp.second + fh};
            ov += boxes_overlap_area(s.ep_bot, x, y, {fb}, 0.0, 0.0);
            ov += boxes_overlap_area(s.pour_bot, x, y, {fb}, 0.0, 0.0);
        }
    }
    return ov;
}

void push_clamped_guard(std::vector<std::tuple<Box4, int>>& out,
                        double x0, double y0, double x1, double y1, double pad, int mask) {
    double ax0 = x0 - pad, ay0 = y0 - pad, ax1 = x1 + pad, ay1 = y1 + pad;
    if (ax0 > ax1) ax0 = ax1 = (ax0 + ax1) / 2.0;
    if (ay0 > ay1) ay0 = ay1 = (ay0 + ay1) / 2.0;
    out.emplace_back(Box4{ax0, ay0, ax1, ay1}, mask);
}

void push_padded_boxes(std::vector<std::tuple<Box4, int>>& out,
                       const std::vector<Box4>& src, double ox, double oy, double pad, int mask) {
    for (const auto& r : src)
        push_clamped_guard(out, ox + r.x0, oy + r.y0, ox + r.x1, oy + r.y1, pad, mask);
}

void append_daughter_jack_guards(std::vector<std::tuple<Box4, int>>& out,
                                 const PackContext& ctx, const DaughterGuardFlags& flags,
                                 bool jack_mp_exit = true) {
    const double pc = ctx.pack_clear;
    const double conn_fringe =
        layout::constants::inductor_connector_emi_fringe.value / layout::constants::nano_scale.value;
    if (flags.has_ep || flags.has_pour) {
        const double fi = daughter_fiducial_inset_mm.value;
        const double fh = daughter_fiducial_half_mm.value;
        const int bm = (flags.has_ep ? occ_bit(OccShadowBit::ep_bot) : 0) |
                       (flags.has_pour ? occ_bit(OccShadowBit::pour_bot) : 0);
        for (const auto& fp : {FloorplanPoint{fi, fi},
                               FloorplanPoint{ctx.bw - fi, ctx.bh - fi},
                               FloorplanPoint{fi, ctx.bh - fi}})
            push_clamped_guard(out, fp.first - fh, fp.second - fh, fp.first + fh, fp.second + fh, -pc, bm);
    }
    const double exit_m = daughter_jack_exit_margin_mm.value;
    const int ep_bot_mask = (flags.has_ep ? occ_bit(OccShadowBit::ep_bot) : 0) |
                            (flags.has_pour ? occ_bit(OccShadowBit::pour_bot) : 0);
    for (const auto& j : ctx.engine.plan.som.js) {
        const double x0 = ctx.engine.plan.som_x + j.x - j.w / 2.0, y0 = ctx.engine.plan.som_y + j.y - j.h / 2.0;
        const double x1 = ctx.engine.plan.som_x + j.x + j.w / 2.0, y1 = ctx.engine.plan.som_y + j.y + j.h / 2.0;
        if (flags.has_bga_top) push_clamped_guard(out, x0, y0, x1, y1, -pc, occ_bit(OccShadowBit::bga_top));
        if (jack_mp_exit && flags.has_multipin_top)
            push_clamped_guard(out, x0, y0, x1, y1, exit_m - pc, occ_bit(OccShadowBit::mp_top));
        if (flags.has_ep_top)
            push_clamped_guard(out, x0, y0, x1, y1, -pc, occ_bit(OccShadowBit::ep_top) | occ_bit(OccShadowBit::pour_top));
        if (ep_bot_mask) push_clamped_guard(out, x0, y0, x1, y1, -pc, ep_bot_mask);
        if (flags.has_emi)
            push_clamped_guard(out, x0, y0, x1, y1, conn_fringe - pc, occ_bit(OccShadowBit::emi_top) | occ_bit(OccShadowBit::emi_bot));
    }
    for (const auto& ec : ctx.engine.daughter_escape_corridors) {
        const double x0 = ctx.engine.plan.som_x + ec.x0, y0 = ctx.engine.plan.som_y + ec.y0;
        const double x1 = ctx.engine.plan.som_x + ec.x1, y1 = ctx.engine.plan.som_y + ec.y1;
        if (flags.has_ep_top)
            push_clamped_guard(out, x0, y0, x1, y1, -pc, occ_bit(OccShadowBit::ep_top) | occ_bit(OccShadowBit::pour_top));
        if (ep_bot_mask) push_clamped_guard(out, x0, y0, x1, y1, -pc, ep_bot_mask);
        if (flags.has_emi)
            push_clamped_guard(out, x0, y0, x1, y1, conn_fringe - pc, occ_bit(OccShadowBit::emi_top) | occ_bit(OccShadowBit::emi_bot));
    }
    if (!flags.diff_jack_indices.empty()) {
        const double diff_gap =
            layout::constants::diff_opposite_face_gap.value / layout::constants::nano_scale.value +
            daughter_jack_diff_pad_mm.value;
        for (const std::size_t ji : flags.diff_jack_indices) {
            if (ji < ctx.engine.plan.som.js.size()) {
                const auto& j = ctx.engine.plan.som.js[ji];
                push_clamped_guard(out,
                                   ctx.engine.plan.som_x + j.x - j.w / 2.0,
                                   ctx.engine.plan.som_y + j.y - j.h / 2.0,
                                   ctx.engine.plan.som_x + j.x + j.w / 2.0,
                                   ctx.engine.plan.som_y + j.y + j.h / 2.0,
                                   diff_gap - pc, occ_bit(OccShadowBit::diff_j_top));
            }
        }
    }
}

void append_daughter_immovable_guards(std::vector<std::tuple<Box4, int>>& out,
                                      const Shape& ps, double px, double py,
                                      const DaughterGuardFlags& flags, double pc) {
    if (flags.has_bga_top) {
        push_padded_boxes(out, ps.multipin_bot, px, py, -pc, occ_bit(OccShadowBit::bga_top));
        push_padded_boxes(out, ps.xtal_bot, px, py, -pc, occ_bit(OccShadowBit::mpc_top));
    }
    if (flags.has_bga_bot) {
        push_padded_boxes(out, ps.multipin_top, px, py, -pc, occ_bit(OccShadowBit::bga_bot));
        push_padded_boxes(out, ps.xtal_top, px, py, -pc, occ_bit(OccShadowBit::mpc_bot));
    }
    if (flags.has_multipin_bot) push_padded_boxes(out, ps.bga_shadow_top, px, py, -pc, occ_bit(OccShadowBit::mp_bot));
    if (flags.has_multipin_top) push_padded_boxes(out, ps.bga_shadow_bot, px, py, -pc, occ_bit(OccShadowBit::mp_top));
    if (flags.has_ic) {
        push_padded_boxes(out, ps.emi_top, px, py, -pc, occ_bit(OccShadowBit::ic_bot));
        push_padded_boxes(out, ps.emi_bot, px, py, -pc, occ_bit(OccShadowBit::ic_top));
        push_padded_boxes(out, ps.ep_top, px, py, -pc, occ_bit(OccShadowBit::ic_bot));
        push_padded_boxes(out, ps.ep_bot, px, py, -pc, occ_bit(OccShadowBit::ic_top));
        push_padded_boxes(out, ps.pour_top, px, py, -pc, occ_bit(OccShadowBit::ic_bot));
        push_padded_boxes(out, ps.pour_bot, px, py, -pc, occ_bit(OccShadowBit::ic_top));
    }
    if (flags.has_emi) {
        push_padded_boxes(out, ps.ic_top, px, py, -pc, occ_bit(OccShadowBit::emi_bot));
        push_padded_boxes(out, ps.ic_bot, px, py, -pc, occ_bit(OccShadowBit::emi_top));
        push_padded_boxes(out, ps.xtal_top, px, py, -pc, occ_bit(OccShadowBit::emi_bot));
        push_padded_boxes(out, ps.xtal_bot, px, py, -pc, occ_bit(OccShadowBit::emi_top));
    }
    if (flags.has_pour) {
        push_padded_boxes(out, ps.ic_top, px, py, -pc, occ_bit(OccShadowBit::pour_bot));
        push_padded_boxes(out, ps.ic_bot, px, py, -pc, occ_bit(OccShadowBit::pour_top));
        push_padded_boxes(out, ps.xtal_top, px, py, -pc, occ_bit(OccShadowBit::pour_bot));
        push_padded_boxes(out, ps.xtal_bot, px, py, -pc, occ_bit(OccShadowBit::pour_top));
    }
    if (flags.has_ep) {
        push_padded_boxes(out, ps.ic_top, px, py, -pc, occ_bit(OccShadowBit::ep_bot));
        push_padded_boxes(out, ps.ic_bot, px, py, -pc, occ_bit(OccShadowBit::ep_top));
        push_padded_boxes(out, ps.xtal_top, px, py, -pc, occ_bit(OccShadowBit::ep_bot));
        push_padded_boxes(out, ps.xtal_bot, px, py, -pc, occ_bit(OccShadowBit::ep_top));
    }
    if (flags.has_xtal) {
        push_padded_boxes(out, ps.ep_top, px, py, -pc, occ_bit(OccShadowBit::xtal_bot));
        push_padded_boxes(out, ps.ep_bot, px, py, -pc, occ_bit(OccShadowBit::xtal_top));
        push_padded_boxes(out, ps.pour_top, px, py, -pc, occ_bit(OccShadowBit::xtal_bot));
        push_padded_boxes(out, ps.pour_bot, px, py, -pc, occ_bit(OccShadowBit::xtal_top));
        push_padded_boxes(out, ps.emi_top, px, py, -pc, occ_bit(OccShadowBit::xtal_bot));
        push_padded_boxes(out, ps.emi_bot, px, py, -pc, occ_bit(OccShadowBit::xtal_top));
        if (!ps.bga_shadow_top.empty())
            push_padded_boxes(out, ps.mp_court_top, px, py, -pc, occ_bit(OccShadowBit::xtal_bot));
        if (!ps.bga_shadow_bot.empty())
            push_padded_boxes(out, ps.mp_court_bot, px, py, -pc, occ_bit(OccShadowBit::xtal_top));
    }
}

void append_daughter_soft_emi_guards(std::vector<std::tuple<Box4, int>>& out,
                                     const Shape& ps, double px, double py,
                                     const DaughterGuardFlags& flags, double emi_fringe, double pc) {
    if (flags.has_emi) {
        push_padded_boxes(out, ps.ic_top, px, py, -pc, occ_bit(OccShadowBit::emi_bot));
        push_padded_boxes(out, ps.ic_bot, px, py, -pc, occ_bit(OccShadowBit::emi_top));
        push_padded_boxes(out, ps.sens_top, px, py, emi_fringe - pc, occ_bit(OccShadowBit::emi_top) | occ_bit(OccShadowBit::emi_bot));
        push_padded_boxes(out, ps.sens_bot, px, py, emi_fringe - pc, occ_bit(OccShadowBit::emi_top) | occ_bit(OccShadowBit::emi_bot));
    }
    if (flags.has_sens) {
        push_padded_boxes(out, ps.emi_top, px, py, emi_fringe - pc, occ_bit(OccShadowBit::sens_top) | occ_bit(OccShadowBit::sens_bot));
        push_padded_boxes(out, ps.emi_bot, px, py, emi_fringe - pc, occ_bit(OccShadowBit::sens_top) | occ_bit(OccShadowBit::sens_bot));
    }
    if (flags.has_xtal) {
        push_padded_boxes(out, ps.ic_top, px, py, -pc, occ_bit(OccShadowBit::xtal_bot));
        push_padded_boxes(out, ps.ic_bot, px, py, -pc, occ_bit(OccShadowBit::xtal_top));
        push_padded_boxes(out, ps.emi_top, px, py, emi_fringe - pc, occ_bit(OccShadowBit::xtal_top) | occ_bit(OccShadowBit::xtal_bot));
        push_padded_boxes(out, ps.emi_bot, px, py, emi_fringe - pc, occ_bit(OccShadowBit::xtal_top) | occ_bit(OccShadowBit::xtal_bot));
    }
    if (flags.has_ic) {
        push_padded_boxes(out, ps.emi_top, px, py, -pc, occ_bit(OccShadowBit::ic_bot));
        push_padded_boxes(out, ps.emi_bot, px, py, -pc, occ_bit(OccShadowBit::ic_top));
        push_padded_boxes(out, ps.xtal_top, px, py, -pc, occ_bit(OccShadowBit::ic_bot));
        push_padded_boxes(out, ps.xtal_bot, px, py, -pc, occ_bit(OccShadowBit::ic_top));
    }
}

std::vector<std::tuple<Box4, int>> daughter_seat_guards(
    const PackContext& ctx, const DaughterGuardFlags& flags, const std::string& skip_name = {}) {
    std::vector<std::tuple<Box4, int>> out;
    if (!ctx.engine.in.project.daughter_mode) return out;
    const double pc = ctx.pack_clear;
    const double emi_fringe =
        layout::constants::inductor_emi_fringe.value / layout::constants::nano_scale.value;
    append_daughter_jack_guards(out, ctx, flags);
    for (const auto* p : ctx.live_in_occ) {
        if (!skip_name.empty() && p->name == skip_name) continue;
        const auto pit = ctx.shapes.find(p->name);
        if (pit == ctx.shapes.end() || p->shape_idx < 0 ||
            static_cast<std::size_t>(p->shape_idx) >= pit->second.size())
            continue;
        const auto& ps = pit->second[static_cast<std::size_t>(p->shape_idx)];
        push_padded_boxes(out, ps.pour_top, p->x, p->y, -pc, occ_bottom);
        push_padded_boxes(out, ps.pour_bot, p->x, p->y, -pc, occ_top);
        push_padded_boxes(out, ps.ep_top, p->x, p->y, -pc, occ_bottom);
        push_padded_boxes(out, ps.ep_bot, p->x, p->y, -pc, occ_top);
        if (flags.has_ep || flags.has_pour) {
            const int tm = (flags.has_ep ? occ_bit(OccShadowBit::ep_top) : 0) |
                           (flags.has_pour ? occ_bit(OccShadowBit::pour_top) : 0);
            const int bm = (flags.has_ep ? occ_bit(OccShadowBit::ep_bot) : 0) |
                           (flags.has_pour ? occ_bit(OccShadowBit::pour_bot) : 0);
            for (const auto& c : ps.comps) {
                if ((c.mask & occ_bottom) != 0)
                    push_clamped_guard(out, p->x + c.dx, p->y + c.dy,
                                       p->x + c.dx + c.w, p->y + c.dy + c.h, -pc, tm);
                if ((c.mask & occ_top) != 0)
                    push_clamped_guard(out, p->x + c.dx, p->y + c.dy,
                                       p->x + c.dx + c.w, p->y + c.dy + c.h, -pc, bm);
            }
        }
        append_daughter_immovable_guards(out, ps, p->x, p->y, flags, pc);
        append_daughter_soft_emi_guards(out, ps, p->x, p->y, flags, emi_fringe, pc);
    }
    return out;
}

std::vector<std::tuple<Box4, int>> daughter_bga_hard_guards(
    const PackContext& ctx, const DaughterGuardFlags& flags, const std::string& skip_name = {},
    bool jack_mp_exit = true) {
    std::vector<std::tuple<Box4, int>> out;
    if (!ctx.engine.in.project.daughter_mode) return out;
    const double pc = ctx.pack_clear;
    append_daughter_jack_guards(out, ctx, flags, jack_mp_exit);
    for (const auto* p : ctx.live_in_occ) {
        if (!skip_name.empty() && p->name == skip_name) continue;
        const auto pit = ctx.shapes.find(p->name);
        if (pit == ctx.shapes.end() || p->shape_idx < 0 ||
            static_cast<std::size_t>(p->shape_idx) >= pit->second.size())
            continue;
        const auto& ps = pit->second[static_cast<std::size_t>(p->shape_idx)];
        append_daughter_immovable_guards(out, ps, p->x, p->y, flags, pc);
    }
    return out;
}

void append_shape_shadow_comps(std::vector<Comp>& dst, const Shape& vs) {
    auto append_boxes = [&](const std::vector<Box4>& src, int mask) {
        for (const auto& r : src)
            if (r.x1 > r.x0 && r.y1 > r.y0)
                dst.push_back({r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, mask, {}, {}});
    };
    append_boxes(vs.bga_shadow_top, occ_bit(OccShadowBit::bga_top));
    append_boxes(vs.bga_shadow_bot, occ_bit(OccShadowBit::bga_bot));
    append_boxes(vs.multipin_top, occ_bit(OccShadowBit::mp_top));
    append_boxes(vs.multipin_bot, occ_bit(OccShadowBit::mp_bot));
    append_boxes(vs.ep_top, occ_bit(OccShadowBit::ep_top));
    append_boxes(vs.ep_bot, occ_bit(OccShadowBit::ep_bot));
    append_boxes(vs.pour_top, occ_bit(OccShadowBit::pour_top));
    append_boxes(vs.pour_bot, occ_bit(OccShadowBit::pour_bot));
    append_boxes(vs.emi_top, occ_bit(OccShadowBit::emi_top));
    append_boxes(vs.emi_bot, occ_bit(OccShadowBit::emi_bot));
    append_boxes(vs.ic_top, occ_bit(OccShadowBit::ic_top));
    append_boxes(vs.ic_bot, occ_bit(OccShadowBit::ic_bot));
    append_boxes(vs.sens_top, occ_bit(OccShadowBit::sens_top));
    append_boxes(vs.sens_bot, occ_bit(OccShadowBit::sens_bot));
    append_boxes(vs.xtal_top, occ_bit(OccShadowBit::xtal_top));
    append_boxes(vs.xtal_bot, occ_bit(OccShadowBit::xtal_bot));
    append_boxes(vs.mp_court_top, occ_bit(OccShadowBit::mpc_top));
    append_boxes(vs.mp_court_bot, occ_bit(OccShadowBit::mpc_bot));
    for (const auto& [r, ji] : vs.diff_jack_top) {
        (void)ji;
        if (r.x1 > r.x0 && r.y1 > r.y0)
            dst.push_back({r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, occ_bit(OccShadowBit::diff_j_top), {}, {}});
    }
}

void attach_bga_shadow_comps(std::vector<SeatShapeCand>& cands, const std::vector<Shape>& variants) {
    for (auto& cand : cands) {
        if (cand.index < 0 || static_cast<std::size_t>(cand.index) >= variants.size()) continue;
        append_shape_shadow_comps(cand.comps, variants[static_cast<std::size_t>(cand.index)]);
    }
}

void strip_bga_shadow_comps(std::vector<SeatShapeHit>& hits) {
    for (auto& h : hits) {
        h.comps.erase(std::remove_if(h.comps.begin(), h.comps.end(),
                                     [](const Comp& c) { return (c.mask & occ_punch) == 0; }),
                      h.comps.end());
    }
}

double daughter_emi_conflict(const PackContext& ctx, const Shape& cand, const SeatShapeHit& h) {
    const Engine& eng = ctx.engine;
    const double conn_fringe =
        layout::constants::inductor_connector_emi_fringe.value / layout::constants::nano_scale.value;
    const double emi_fringe =
        layout::constants::inductor_emi_fringe.value / layout::constants::nano_scale.value;
    double ov = daughter_conn_conflict(eng, cand, h.x, h.y, conn_fringe);
    for (const auto* p : ctx.live_in_occ) {
        const auto pit = ctx.shapes.find(p->name);
        if (pit == ctx.shapes.end() || p->shape_idx < 0 ||
            static_cast<std::size_t>(p->shape_idx) >= pit->second.size())
            continue;
        ov += daughter_pair_conflict(cand, h.x, h.y,
                                     pit->second[static_cast<std::size_t>(p->shape_idx)], p->x, p->y, emi_fringe);
    }
    return ov;
}

template<class EvalFn>
void select_face_balanced_hit(PackContext& ctx, const std::string& name,
                              const std::vector<Shape>& variants,
                              const std::vector<SeatShapeHit>& hits,
                              double incumbent, double challenger, EvalFn& evaluate,
                              SeatShapeHit& best, double& selected) {
    const Engine& eng = ctx.engine;
    const bool is_array = daughter_bay_seed(eng) && daughter_is_array_block(ctx, name);
    using GuardKey = std::tuple<bool, double>;
    std::vector<GuardKey> guards;
    std::vector<double> peaks, areas;
    guards.reserve(hits.size());
    peaks.reserve(hits.size());
    areas.reserve(hits.size());
    for (const auto& h : hits) {
        const auto [ht, hb] = shape_face_loads(h.comps);
        const bool stitch = daughter_stitch_overlap_penalty(eng, variants[h.index].comps, h) > 0.0;
        const double emi = daughter_emi_conflict(ctx, variants[h.index], h);
        guards.emplace_back(stitch, emi);
        peaks.push_back(std::max(ctx.daughter_top_load + ht, ctx.daughter_bot_load + hb));
        areas.push_back(block_area(h.w, h.h, ctx.counts));
    }
    const GuardKey best_guard = *std::min_element(guards.begin(), guards.end());
    double min_peak = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < hits.size(); ++i)
        if (guards[i] == best_guard) min_peak = std::min(min_peak, peaks[i]);
    const double peak_cap = min_peak + daughter_face_balance_slack.value;
    double min_area = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < hits.size(); ++i)
        if (guards[i] == best_guard && peaks[i] <= peak_cap) min_area = std::min(min_area, areas[i]);
    const double area_cap = min_area * daughter_shape_area_ratio.value;
    std::optional<std::tuple<double, double, double, double, double, int>> best_rank;
    std::size_t best_idx = 0;
    double best_wire = incumbent;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        if (guards[i] != best_guard || peaks[i] > peak_cap || areas[i] > area_cap) continue;
        const auto& h = hits[i];
        const double wire = i == 0 ? incumbent : (i == 1 ? challenger : evaluate(h, true).value());
        const auto jm = is_array ? daughter_array_jack_metrics(eng, name, h.index, h.x, h.y)
                                 : DaughterArrayJackMetrics{};
        const auto cand = (is_array && jm.edges > 0)
            ? std::make_tuple(jm.orient_score_mm, static_cast<double>(jm.crossings), areas[i], peaks[i], wire, h.index)
            : (ctx.fill_anchor
                ? std::make_tuple(h.dist_key, areas[i], peaks[i], wire, 0.0, h.index)
                : std::make_tuple(wire, areas[i], peaks[i], h.dist_key, 0.0, h.index));
        if (!best_rank || cand < *best_rank) {
            best_rank = cand;
            best_idx = i;
            best_wire = wire;
        }
    }
    best = hits[best_idx];
    selected = best_wire;
}

template<class EvalFn>
void select_area_first_hit(PackContext& ctx, const std::vector<Shape>& variants,
                           const std::vector<SeatShapeHit>& hits,
                           double incumbent, double challenger, EvalFn& evaluate,
                           SeatShapeHit& best, double& selected) {
    Engine& eng = ctx.engine;
    std::vector<double> areas;
    areas.reserve(hits.size());
    for (const auto& h : hits) areas.push_back(block_area(h.w, h.h, ctx.counts));
    const double minimum = *std::min_element(areas.begin(), areas.end());
    std::optional<OutlineCandidate> rank;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        const bool competitive = areas[i] == minimum;
        auto value = i == 0 ? std::optional<double>(incumbent)
                            : (i == 1 ? std::optional<double>(challenger)
                                      : evaluate(h, competitive));
        if (!competitive) continue;
        double est = value.value();
        if (eng.in.project.daughter_mode)
            est += daughter_stitch_overlap_penalty(eng, variants[h.index].comps, h) * 100.;
        const OutlineCandidate candidate{areas[i], h.w, h.h, est, 0};
        if (!rank || prefer_outline(candidate, *rank)) {
            rank = candidate;
            best = h;
            selected = *value;
        }
    }
}

void apply_quality_tiebreak(const Engine& eng, const std::string& name,
                            const std::vector<SeatShapeHit>& hits,
                            const std::vector<double>& evaluated,
                            SeatShapeHit& best, double& selected) {
    const OwnedShapeTieRank primary{best.index, true, best.w, best.h,
                                    selected, best.dist_key, best.side};
    std::vector<OwnedShapeTieRank> bucket;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        OwnedShapeTieRank rank{h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side};
        if (owned_shape_same_primary_rank(rank, primary)) bucket.push_back(rank);
    }
    const auto winner = owned_shape_select_tied_bucket(true, eng.in.owned_shape_quality, name, bucket);
    if (winner) {
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].index == *winner) {
                best = hits[i];
                selected = evaluated.at(i);
                break;
            }
        }
    }
    if (eng.in.experiment && eng.in.experiment->owned_quality_first) {
        std::vector<OwnedShapeLocatedRank> alternatives;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            const auto& h = hits[i];
            alternatives.push_back({{h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side}, h.x, h.y});
        }
        const int choice = owned_shape_select_same_pose_quality(eng.in.owned_shape_quality, name,
                                                                  alternatives, best.index);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].index == choice) {
                best = hits[i];
                selected = evaluated.at(i);
                break;
            }
        }
    }
}

void record_shape_selection(PackContext& ctx, const FloorplanBlock& b,
                            const std::vector<SeatShapeHit>& hits,
                            const std::vector<double>& evaluated,
                            const SeatShapeHit& best,
                            double incumbent, double challenger, double selected,
                            bool observe_selection) {
    Engine& eng = ctx.engine;
    if (ctx.trace_choices && ctx.traced_choices.insert(b.name).second) {
        auto indices = face_diverse_replay_indices(hits, best);
        eng.shape_replay_trace->emplace_back(b.name, std::move(indices));
    }
    if (observe_selection) {
        std::vector<OwnedShapeTieRank> alternatives;
        alternatives.reserve(evaluated.size());
        for (std::size_t i = 0; i < evaluated.size(); ++i) {
            const auto& h = hits[i];
            alternatives.push_back({h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side});
        }
        eng.in.experiment->owned_shape_selection_completed(b.name, alternatives, eng.in.owned_shape_quality, best.index);
    }
    eng.side_offers[b.name] = {hits[0].side + "(incumbent)/" + (eng.in.compact_search ? "all-shapes" : hits[1].side),
                               best.side, best.index, incumbent, eng.in.compact_search ? selected : challenger};
    if (eng.in.compact_search && std::all_of(hits.begin(), hits.end(), [&](const auto& h) { return h.side == hits[0].side; }))
        eng.side_offers[b.name] = {best.side, best.side, best.index, std::nullopt, std::nullopt};
}

template<class EvalFn>
void select_best_from_multiple_hits(PackContext& ctx, FloorplanBlock& b,
                                    const std::vector<Shape>& variants,
                                    const std::vector<SeatShapeHit>& hits,
                                    EvalFn& evaluate, SeatShapeHit& best) {
    Engine& eng = ctx.engine;
    const auto judge = [&](const SeatShapeHit& h) { return evaluate(h, true).value(); };
    const double incumbent = judge(hits[0]);
    const double challenger = judge(hits[1]);
    const auto quality = eng.in.owned_shape_quality.lower_bound({b.name, 0});
    const bool has_quality = eng.in.compact_search && quality != eng.in.owned_shape_quality.end() &&
                             quality->first.first == b.name;
    const bool observe_selection = eng.in.experiment && bool(eng.in.experiment->owned_shape_selection_completed);
    const bool area_first = (eng.in.compact_search && eng.in.experiment && eng.in.experiment->shape_area_first) ||
                            (eng.in.project.daughter_mode && ctx.daughter_area_first);
    const bool balance_faces = eng.in.project.daughter_mode && ctx.daughter_balance_faces;
    double selected = incumbent;
    std::vector<double> evaluated;
    if (balance_faces && !observe_selection) {
        select_face_balanced_hit(ctx, b.name, variants, hits, incumbent, challenger, evaluate, best, selected);
    } else if (area_first && !observe_selection) {
        select_area_first_hit(ctx, variants, hits, incumbent, challenger, evaluate, best, selected);
    } else {
        if (has_quality || observe_selection || area_first) {
            evaluated.reserve(hits.size());
            evaluated = {incumbent, challenger};
        }
        if (pick_sided_challenger(incumbent, challenger, 1e-6)) best = hits[1];
        selected = best.index == hits[1].index ? challenger : incumbent;
        if (eng.in.compact_search || eng.in.project.daughter_mode) {
            for (std::size_t i = 2; i < hits.size(); ++i) {
                const double value = judge(hits[i]);
                if (has_quality || observe_selection || area_first) evaluated.push_back(value);
                if (pick_sided_challenger(selected, value, 1e-6)) { best = hits[i]; selected = value; }
            }
        }
        if (has_quality) apply_quality_tiebreak(eng, b.name, hits, evaluated, best, selected);
        if (area_first) {
            std::optional<OutlineCandidate> rank;
            for (std::size_t i = 0; i < hits.size(); ++i) {
                const auto& h = hits[i];
                const OutlineCandidate candidate{block_area(h.w, h.h, ctx.counts), h.w, h.h, evaluated.at(i), 0};
                if (!rank || prefer_outline(candidate, *rank)) {
                    rank = candidate;
                    best = h;
                    selected = evaluated.at(i);
                }
            }
        }
    }
    record_shape_selection(ctx, b, hits, evaluated, best, incumbent, challenger, selected, observe_selection);
}

}

void PackContext::rejected(const std::string& stage, const std::string& subject, bool phase_compact,
                           const std::vector<std::string>& diagnostics) const {
    if (!subject.empty()) engine.rejected_subjects.insert(subject);
    std::string reason = stage + (subject.empty() ? "" : " " + subject);
    for (const auto& line : diagnostics) {
        if (line.rfind("REJECT", 0) == 0) {
            std::string kept;
            for (std::size_t at = 0; at < line.size();) {
                const auto margin = line.find(" margin ", at);
                if (margin == std::string::npos) { kept += line.substr(at); break; }
                kept += line.substr(at, margin - at);
                const auto next = line.find(';', margin);
                at = next == std::string::npos ? line.size() : next;
            }
            reason += ": " + kept;
            break;
        }
    }
    ++engine.rejection_reasons[reason];
    if (engine.in.experiment && engine.in.experiment->stage_rejected)
        engine.in.experiment->stage_rejected({bw, bh, stage, subject, phase_compact,
                                              engine.plan.punch_free, engine.compact_order, diagnostics});
}

void PackContext::occ_put(const FloorplanBlock& b) {
    const auto& comps = map_get(chosen, b.name);
    occ->add(b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
             engine.reservation_mask(b.name, b.shape_idx, b.side), comps, counts);
    live_in_occ.push_back(&b);
    if (engine.in.project.daughter_mode) {
        const auto [tl, bl] = shape_face_loads(comps);
        daughter_top_load += tl;
        daughter_bot_load += bl;
    }
}

void PackContext::occ_pull(const FloorplanBlock& b) {
    const auto& comps = map_get(chosen, b.name);
    occ->remove(b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
                engine.reservation_mask(b.name, b.shape_idx, b.side), comps, counts);
    live_in_occ.erase(std::remove(live_in_occ.begin(), live_in_occ.end(), &b), live_in_occ.end());
    if (engine.in.project.daughter_mode) {
        const auto [tl, bl] = shape_face_loads(comps);
        daughter_top_load -= tl;
        daughter_bot_load -= bl;
    }
}

std::optional<Box4> PackContext::selected_hull(const std::string& name, int shape_index) const {
    if (shape_index) {
        const auto m = engine.in.compose.shape_metrics.find({name, shape_index});
        return m == engine.in.compose.shape_metrics.end() ? std::nullopt : pad_union_hull(m->second.pad_union);
    }
    const auto m = engine.in.compose.metrics.find(name);
    return m == engine.in.compose.metrics.end() ? std::nullopt : pad_union_hull(m->second.pad_union);
}

void PackContext::near_domain(const FloorplanBlock& b, int shape_index,
                              std::tuple<double, double, double, double>& window) {
    const auto key = std::make_pair(b.name, shape_index);
    auto found = near_domains.find(key);
    if (found == near_domains.end()) {
        const auto infinity = std::numeric_limits<double>::infinity();
        auto win = std::make_tuple(-infinity, infinity, -infinity, infinity);
        for (const auto& term : engine.in.compose.index.hard) {
            if (term.kind != "near_max" || !term.bound) continue;
            const auto other = term.subject == b.name ? term.target()
                                                      : (term.target() == b.name ? term.subject : std::string{});
            if (other.empty()) continue;
            const auto hull = selected_hull(b.name, shape_index);
            if (!hull) continue;
            std::optional<Box4> target;
            for (const auto& jack : engine.plan.som.js) {
                if (jack.ref.empty() || other != engine.module_sheet(jack.ref)) continue;
                target = Box4{engine.plan.som_x + jack.x - jack.w / 2, engine.plan.som_y + jack.y - jack.h / 2,
                              engine.plan.som_x + jack.x + jack.w / 2, engine.plan.som_y + jack.y + jack.h / 2};
                break;
            }
            if (!target) {
                for (const auto& edge : engine.plan.edge_blocks) {
                    if (edge.name == other) {
                        if (const auto local = selected_hull(edge.name, edge.shape_idx))
                            target = Box4{edge.x + local->x0, edge.y + local->y0,
                                          edge.x + local->x1, edge.y + local->y1};
                        break;
                    }
                }
            }
            if (target) {
                const auto domain = near_translation_domain(*hull, *target, *term.bound, lattice_step);
                std::get<0>(win) = std::max(std::get<0>(win), domain.x0);
                std::get<1>(win) = std::min(std::get<1>(win), domain.x1);
                std::get<2>(win) = std::max(std::get<2>(win), domain.y0);
                std::get<3>(win) = std::min(std::get<3>(win), domain.y1);
            }
        }
        found = near_domains.emplace(key, win).first;
    }
    const auto& domain = found->second;
    std::get<0>(window) = std::max(std::get<0>(window), std::get<0>(domain));
    std::get<1>(window) = std::min(std::get<1>(window), std::get<1>(domain));
    std::get<2>(window) = std::max(std::get<2>(window), std::get<2>(domain));
    std::get<3>(window) = std::min(std::get<3>(window), std::get<3>(domain));
}

bool PackContext::has_stitch_monolith(const std::vector<Comp>& comps) const {
    if (!engine.in.project.daughter_mode || engine.daughter_stitch_windows.empty()) return false;
    const double stitch_monolith_diam = 2.0 * layout::constants::daughter_stitch_half_width.value;
    for (const auto& c : comps)
        if ((c.mask & occ_top) != 0 && std::min(c.w, c.h) >= stitch_monolith_diam) return true;
    return false;
}

std::optional<Pose> PackContext::place_near_block(const FloorplanBlock& b, int shape_index, FloorplanPoint a,
                                                  double w, double h, Halo reach, Halo inset, int mask,
                                                  const std::vector<Comp>& comps,
                                                  const FloorplanBlock* evicted) {
    std::tuple<double, double, double, double> win{-bw, 2 * bw, -bh, 2 * bh};
    if (evicted)
        win = evict_window(evicted->x, evicted->y, evicted->w, evicted->h,
                           evicted->fanout_reach, evicted->fanout_inset,
                           map_get(chosen, evicted->name), w, h, reach, inset, comps, pack_clear);
    near_domain(b, shape_index, win);
    if (engine.in.project.daughter_mode) {
        const double m = daughter_edge_setback_mm.value;
        std::get<0>(win) = std::max(std::get<0>(win), m);
        std::get<1>(win) = std::min(std::get<1>(win), bw - w - m);
        std::get<2>(win) = std::max(std::get<2>(win), m);
        std::get<3>(win) = std::min(std::get<3>(win), bh - h - m);
    }
    StitchWindowGuard guard(*occ, engine.daughter_stitch_windows, engine.plan.som_x,
                            engine.plan.som_y, counts, has_stitch_monolith(comps));
    DaughterGuardFlags bga_flags;
    const Shape* shape_ptr = nullptr;
    if (engine.in.project.daughter_mode) {
        if (const auto vit = shapes.find(b.name); vit != shapes.end() && shape_index >= 0 &&
            static_cast<std::size_t>(shape_index) < vit->second.size()) {
            const auto& vs = vit->second[static_cast<std::size_t>(shape_index)];
            shape_ptr = &vs;
            bga_flags.has_emi = !vs.emi_top.empty() || !vs.emi_bot.empty();
            bga_flags.has_sens = !vs.sens_top.empty() || !vs.sens_bot.empty();
            bga_flags.has_xtal = !vs.xtal_top.empty() || !vs.xtal_bot.empty();
            bga_flags.has_ic = !vs.ic_top.empty() || !vs.ic_bot.empty();
            bga_flags.has_pour = !vs.pour_top.empty() || !vs.pour_bot.empty();
            bga_flags.has_ep = !vs.ep_top.empty() || !vs.ep_bot.empty();
            bga_flags.has_ep_top = !vs.ep_top.empty() || !vs.pour_top.empty();
            bga_flags.has_bga_top = !vs.bga_shadow_top.empty();
            bga_flags.has_bga_bot = !vs.bga_shadow_bot.empty();
            bga_flags.has_multipin_top = !vs.multipin_top.empty();
            bga_flags.has_multipin_bot = !vs.multipin_bot.empty();
            for (const auto& [r, ji] : vs.diff_jack_top) { (void)r; bga_flags.diff_jack_indices.insert(ji); }
        }
    }
    const bool use_bga_guard = bga_flags.has_bga_top || bga_flags.has_bga_bot ||
                               bga_flags.has_multipin_top || bga_flags.has_multipin_bot ||
                               bga_flags.has_ep_top || bga_flags.has_ep || bga_flags.has_emi ||
                               bga_flags.has_pour || bga_flags.has_xtal || bga_flags.has_ic ||
                               !bga_flags.diff_jack_indices.empty();
    if (use_bga_guard && shape_ptr) {
        const std::string skip = evicted ? evicted->name : b.name;
        FaceBoxGuard fg(*occ, daughter_bga_hard_guards(*this, bga_flags, skip), counts);
        std::vector<Comp> active_comps = comps;
        append_shape_shadow_comps(active_comps, *shape_ptr);
        return occ->place_near(a.first, a.second, w, h, reach, inset, mask, active_comps,
                               std::get<0>(win), std::get<1>(win), std::get<2>(win), std::get<3>(win), counts);
    }
    return occ->place_near(a.first, a.second, w, h, reach, inset, mask, comps,
                           std::get<0>(win), std::get<1>(win), std::get<2>(win), std::get<3>(win), counts);
}

std::vector<std::size_t> PackContext::shape_trial_order(const std::vector<Shape>& variants) const {
    std::vector<std::size_t> ord;
    if (engine.in.project.daughter_mode && daughter_balance_faces) {
        ord.reserve(variants.size());
        for (std::size_t i = 0; i < variants.size(); ++i) ord.push_back(i);
        std::stable_sort(ord.begin(), ord.end(), [&](std::size_t i, std::size_t j) {
            const auto [ti, bi] = shape_face_loads(variants[i].comps);
            const auto [tj, bj] = shape_face_loads(variants[j].comps);
            const double pi = std::max(daughter_top_load + ti, daughter_bot_load + bi);
            const double pj = std::max(daughter_top_load + tj, daughter_bot_load + bj);
            return std::make_tuple(block_area(variants[i].w, variants[i].h, counts), pi)
                 < std::make_tuple(block_area(variants[j].w, variants[j].h, counts), pj);
        });
        return ord;
    }
    if ((engine.in.compact_search && engine.in.experiment && engine.in.experiment->shape_area_first) ||
        (engine.in.project.daughter_mode && daughter_area_first)) {
        std::vector<double> areas;
        areas.reserve(variants.size());
        for (const auto& shape : variants) areas.push_back(block_area(shape.w, shape.h, counts));
        return shape_area_trial_order(areas);
    }
    for (std::size_t i = 0; i < variants.size(); ++i) ord.push_back(i);
    return ord;
}

bool PackContext::seat_block(FloorplanBlock& b, FloorplanPoint a, const FloorplanBlock* evicted) {
    const auto variants = shapes.find(b.name);
    if (variants == shapes.end()) {
        const auto& cc = map_get(co, {b.name, 0});
        const auto p = place_near_block(b, 0, a, b.w, b.h, b.fanout_reach, b.fanout_inset,
                                        engine.reservation_mask(b.name, 0, "top"), cc, evicted);
        if (!p) return false;
        b.shape_idx = 0;
        b.side = "top";
        chosen[b.name] = cc;
        apply_pose(b, *p);
        return true;
    }
    bool monolith = false;
    const auto cands = build_shape_candidates(*this, b, variants->second, a, evicted, monolith);
    DaughterGuardFlags guard_flags;
    if (engine.in.project.daughter_mode)
        for (const auto& vs : variants->second) {
            if (!vs.emi_top.empty() || !vs.emi_bot.empty()) guard_flags.has_emi = true;
            if (!vs.sens_top.empty() || !vs.sens_bot.empty()) guard_flags.has_sens = true;
            if (!vs.xtal_top.empty() || !vs.xtal_bot.empty()) guard_flags.has_xtal = true;
            if (!vs.ic_top.empty() || !vs.ic_bot.empty()) guard_flags.has_ic = true;
            if (!vs.pour_top.empty() || !vs.pour_bot.empty()) guard_flags.has_pour = true;
            if (!vs.ep_top.empty() || !vs.ep_bot.empty()) guard_flags.has_ep = true;
            if (!vs.ep_top.empty() || !vs.pour_top.empty()) guard_flags.has_ep_top = true;
            if (!vs.bga_shadow_top.empty()) guard_flags.has_bga_top = true;
            if (!vs.bga_shadow_bot.empty()) guard_flags.has_bga_bot = true;
            if (!vs.multipin_top.empty()) guard_flags.has_multipin_top = true;
            if (!vs.multipin_bot.empty()) guard_flags.has_multipin_bot = true;
            for (const auto& [r, ji] : vs.diff_jack_top) { (void)r; guard_flags.diff_jack_indices.insert(ji); }
        }
    const std::string skip_name = evicted ? evicted->name : std::string{};
    auto run_seat = [&](bool use_guard, bool fixed_bga_guard, bool jack_mp_exit = true) {
        StitchWindowGuard guard(*occ, engine.daughter_stitch_windows,
                                engine.plan.som_x, engine.plan.som_y, counts, monolith);
        std::vector<std::tuple<Box4, int>> boxes;
        if (use_guard) {
            boxes = daughter_seat_guards(*this, guard_flags, skip_name);
        } else if (fixed_bga_guard) {
            boxes = daughter_bga_hard_guards(*this, guard_flags, skip_name, jack_mp_exit);
        }
        FaceBoxGuard fg(*occ, std::move(boxes), counts);
        std::vector<SeatShapeCand> active_cands = cands;
        const bool use_shadow_comps = use_guard || fixed_bga_guard;
        if (use_shadow_comps) attach_bga_shadow_comps(active_cands, variants->second);
        auto out = (engine.in.compact_search || engine.in.project.daughter_mode)
            ? seat_shape_candidates_on_current_board(*occ, a.first, a.second, active_cands, bw, bh, pack_clear, counts)
            : seat_shape_sides_on_current_board(*occ, a.first, a.second, active_cands, bw, bh, pack_clear, counts);
        if (use_shadow_comps) strip_bga_shadow_comps(out);
        return out;
    };
    const bool is_bga_block = guard_flags.has_bga_top || guard_flags.has_bga_bot;
    const bool hard_shadow_block = is_bga_block || guard_flags.has_multipin_top ||
                                   guard_flags.has_multipin_bot || guard_flags.has_pour ||
                                   guard_flags.has_emi || guard_flags.has_ep || guard_flags.has_xtal ||
                                   guard_flags.has_ic || !guard_flags.diff_jack_indices.empty();
    const bool any_hard_guard = hard_shadow_block || guard_flags.has_ep_top || guard_flags.has_xtal;
    auto hits = run_seat(engine.in.project.daughter_mode, engine.in.project.daughter_mode);
    if (hits.empty() && engine.in.project.daughter_mode && any_hard_guard)
        hits = run_seat(false, true, true);
    if (hits.empty() && engine.in.project.daughter_mode && !is_bga_block &&
        guard_flags.has_multipin_top && placed.empty())
        hits = run_seat(false, true, false);
    if (hits.empty() && engine.in.project.daughter_mode && !hard_shadow_block)
        hits = run_seat(false, false);
    if (hits.empty()) return false;
    std::sort(hits.begin(), hits.end(),
              [](const auto& x, const auto& y) { return std::tie(x.dist_key, x.index) < std::tie(y.dist_key, y.index); });
    auto best = hits.front();
    if (hits.size() == 1) {
        engine.side_offers[b.name] = {best.side, best.side, best.index, std::nullopt, std::nullopt};
    } else {
        std::vector<const FloorplanBlock*> partial;
        partial.reserve(engine.plan.edge_blocks.size() + placed.size() + 1);
        for (const auto& e : engine.plan.edge_blocks) partial.push_back(&e);
        partial.insert(partial.end(), placed.begin(), placed.end());
        partial.push_back(&b);
        auto evaluate = [&](const SeatShapeHit& h, bool score) {
            const auto saved = b;
            apply_pose(b, {h.x, h.y, h.w, h.h});
            b.shape_idx = h.index;
            b.side = h.side;
            std::optional<double> value;
            try { value = engine.evaluate_estimate(partial, b.name, score); } catch (...) { b = saved; throw; }
            b = saved;
            return value;
        };
        select_best_from_multiple_hits(*this, b, variants->second, hits, evaluate, best);
    }
    apply_pose(b, {best.x, best.y, best.w, best.h});
    b.shape_idx = best.index;
    b.side = best.side;
    b.fanout_reach = best.reach;
    b.fanout_inset = best.inset;
    b.area = block_area(b.w, b.h, counts);
    chosen[b.name] = best.comps;
    return true;
}

double daughter_plan_conflict(const Engine& eng) {
    if (!eng.in.project.daughter_mode) return 0.0;
    const int policy = eng.plan.punch_free ? 1 : 0;
    const auto& shapes = eng.shape_sets[policy];
    const double conn_fringe =
        layout::constants::inductor_connector_emi_fringe.value / layout::constants::nano_scale.value;
    const double emi_fringe =
        layout::constants::inductor_emi_fringe.value / layout::constants::nano_scale.value;
    std::vector<std::tuple<const Shape*, double, double>> placed;
    placed.reserve(eng.plan.interior_blocks.size());
    for (const auto& b : eng.plan.interior_blocks) {
        const auto it = shapes.find(b.name);
        if (it == shapes.end() || b.shape_idx < 0 ||
            static_cast<std::size_t>(b.shape_idx) >= it->second.size())
            continue;
        placed.emplace_back(&it->second[static_cast<std::size_t>(b.shape_idx)], b.x, b.y);
    }
    double total = 0.0;
    for (std::size_t i = 0; i < placed.size(); ++i) {
        const auto [sa, ax, ay] = placed[i];
        total += daughter_self_conflict(*sa) + daughter_conn_conflict(eng, *sa, ax, ay, conn_fringe);
        for (std::size_t j = i + 1; j < placed.size(); ++j) {
            const auto [sb, bx, by] = placed[j];
            total += daughter_pair_conflict(*sa, ax, ay, *sb, bx, by, emi_fringe);
        }
    }
    return total;
}

namespace {
std::optional<FloorplanPoint> array_zone_pin_xy(
    const CrossPart& part, const CrossNetPin& pin, int shape_idx, double bx, double by) {
    if (shape_idx < 0 || static_cast<std::size_t>(shape_idx) >= pin.pad_slot_by_shape.size())
        return std::nullopt;
    const int slot = pin.pad_slot_by_shape[static_cast<std::size_t>(shape_idx)];
    if (slot < 0 || static_cast<std::size_t>(slot) >= part.pad_table.size())
        return std::nullopt;
    const auto& pts = part.pad_table[static_cast<std::size_t>(slot)];
    if (pts.empty()) return std::nullopt;
    FloorplanPoint off = part.offset;
    if (shape_idx > 0) {
        if (static_cast<std::size_t>(shape_idx) >= part.shape_offsets_vec.size() ||
            !part.shape_offsets_vec[static_cast<std::size_t>(shape_idx)])
            return std::nullopt;
        off = *part.shape_offsets_vec[static_cast<std::size_t>(shape_idx)];
    }
    return FloorplanPoint{bx + off.first + pts.front().first, by + off.second + pts.front().second};
}

std::optional<FloorplanPoint> array_jack_pin_xy(
    const Engine& eng, const CrossPart& part, const CrossNetPin& pin) {
    if (pin.pad_slot_by_shape.empty()) return std::nullopt;
    const int slot = pin.pad_slot_by_shape.front();
    if (slot < 0 || static_cast<std::size_t>(slot) >= part.pad_table.size())
        return std::nullopt;
    const auto& pts = part.pad_table[static_cast<std::size_t>(slot)];
    if (pts.empty()) return std::nullopt;
    return FloorplanPoint{
        eng.plan.som_x + part.offset.first + pts.front().first,
        eng.plan.som_y + part.offset.second + pts.front().second};
}
}

bool daughter_bay_seed(const Engine& eng) {
    if (!eng.in.project.daughter_mode) return false;
    const std::size_t stride = eng.in.daughter_stride ? eng.in.daughter_stride : std::size_t{1};
    if (stride < 2) return false;
    return (eng.in.daughter_seed % stride) >= (stride / 2);
}

bool daughter_is_array_block(const PackContext& ctx, const std::string& name) {
    if (!ctx.engine.in.project.daughter_mode) return false;
    const auto it = ctx.shapes.find(name);
    if (it == ctx.shapes.end()) return false;
    for (const auto& s : it->second)
        if (!s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty()) return true;
    return false;
}

std::optional<FloorplanPoint> daughter_receptacle_centroid(
    const Engine& eng, const std::string& sheet) {
    if (!eng.in.project.daughter_mode || eng.plan.som.js.empty()) return std::nullopt;
    double wx = 0.0, wy = 0.0, total = 0.0;
    if (const auto nit = eng.nets_by_sheet.find(sheet); nit != eng.nets_by_sheet.end()) {
        for (const std::size_t idx : nit->second) {
            const auto& net = eng.cross_nets[idx];
            if (net.pins.size() != 2) continue;
            const auto& p0 = eng.cross_parts[net.pins[0].part];
            const auto& p1 = eng.cross_parts[net.pins[1].part];
            const bool a = p0.owner == CrossPart::Owner::Zone && p0.key == sheet &&
                           p1.owner == CrossPart::Owner::SomJack;
            const bool b = p1.owner == CrossPart::Owner::Zone && p1.key == sheet &&
                           p0.owner == CrossPart::Owner::SomJack;
            if (!a && !b) continue;
            const auto& jp = a ? p1 : p0;
            wx += eng.plan.som_x + jp.offset.first;
            wy += eng.plan.som_y + jp.offset.second;
            total += 1.0;
        }
    }
    if (total > 0.0) return FloorplanPoint{wx / total, wy / total};
    for (const auto& j : eng.plan.som.js) {
        wx += eng.plan.som_x + j.x;
        wy += eng.plan.som_y + j.y;
        total += 1.0;
    }
    return FloorplanPoint{wx / total, wy / total};
}

std::optional<FloorplanPoint> daughter_receptacle_bay_center(const Engine& eng) {
    if (!eng.in.project.daughter_mode || eng.plan.som.js.empty()) return std::nullopt;
    const double bw = eng.plan.board_w;
    const double bh = eng.plan.board_h;
    double x0 = 0.0, y0 = 0.0, x1 = bw, y1 = bh;
    double min_jx0 = bw, max_jx1 = 0.0, min_jy0 = bh, max_jy1 = 0.0;
    bool has_left = false, has_right = false, has_top = false, has_bottom = false;
    for (const auto& j : eng.plan.som.js) {
        const double jx0 = eng.plan.som_x + j.x - j.w / 2.0;
        const double jx1 = eng.plan.som_x + j.x + j.w / 2.0;
        const double jy0 = eng.plan.som_y + j.y - j.h / 2.0;
        const double jy1 = eng.plan.som_y + j.y + j.h / 2.0;
        min_jx0 = std::min(min_jx0, jx0);
        max_jx1 = std::max(max_jx1, jx1);
        min_jy0 = std::min(min_jy0, jy0);
        max_jy1 = std::max(max_jy1, jy1);
        const double dl = jx0, dr = bw - jx1, dt = jy0, db = bh - jy1;
        const double dmin = std::min({dl, dr, dt, db});
        if (dmin == dt && j.w >= j.h) { y0 = std::max(y0, jy1); has_top = true; }
        else if (dmin == db && j.w >= j.h) { y1 = std::min(y1, jy0); has_bottom = true; }
        else if (dmin == dl && j.h > j.w) { x0 = std::max(x0, jx1); has_left = true; }
        else if (dmin == dr && j.h > j.w) { x1 = std::min(x1, jx0); has_right = true; }
    }
    if (!has_left && has_right && min_jx0 < x1) x0 = std::max(x0, min_jx0);
    if (!has_right && has_left && max_jx1 > x0) x1 = std::min(x1, max_jx1);
    if (!has_top && has_bottom && min_jy0 < y1) y0 = std::max(y0, min_jy0);
    if (!has_bottom && has_top && max_jy1 > y0) y1 = std::min(y1, max_jy1);
    if (x1 <= x0 || y1 <= y0) return std::nullopt;
    return FloorplanPoint{(x0 + x1) / 2.0, (y0 + y1) / 2.0};
}

std::optional<Box4> array_block_bounds(
    const Engine& eng, const std::string& sheet, int shape_idx, double bx, double by) {
    const int policy = eng.plan.punch_free ? 1 : 0;
    const auto& shapes = eng.shape_sets[policy];
    const auto sit = shapes.find(sheet);
    if (sit == shapes.end() || shape_idx < 0 ||
        static_cast<std::size_t>(shape_idx) >= sit->second.size())
        return std::nullopt;
    const Shape& s = sit->second[static_cast<std::size_t>(shape_idx)];
    return Box4{bx, by, bx + s.w, by + s.h};
}

std::optional<FloorplanPoint> sheet_face_anchor_point(const Engine& eng, const std::string& sheet) {
    const double bw = eng.plan.board_w;
    const double bh = eng.plan.board_h;
    const double half = daughter_face_anchor_half.value;
    for (const auto& [name, face] : eng.in.project.module_face_anchors) {
        if (name != sheet) continue;
        const char f = edge_char(face);
        if (f == 'W') return FloorplanPoint{0.0, bh * half};
        if (f == 'E') return FloorplanPoint{bw, bh * half};
        if (f == 'N') return FloorplanPoint{bw * half, 0.0};
        if (f == 'S') return FloorplanPoint{bw * half, bh};
    }
    return std::nullopt;
}

std::optional<FloorplanPoint> array_external_target_xy(
    const Engine& eng, const CrossPart& part, const CrossNetPin& pin) {
    if (part.owner == CrossPart::Owner::SomJack) return array_jack_pin_xy(eng, part, pin);
    if (part.owner != CrossPart::Owner::Zone) return std::nullopt;
    for (const auto& b : eng.plan.interior_blocks) {
        if (b.name != part.key) continue;
        if (const auto pt = array_zone_pin_xy(part, pin, b.shape_idx, b.x, b.y)) return pt;
        return FloorplanPoint{b.cx(), b.cy()};
    }
    for (const auto& eb : eng.plan.edge_blocks)
        if (eb.name == part.key) return FloorplanPoint{eb.cx(), eb.cy()};
    return sheet_face_anchor_point(eng, part.key);
}

void record_array_axis_cross(
    const Box4& die, FloorplanPoint zp, FloorplanPoint tp, DaughterArrayJackMetrics& out) {
    const double half = daughter_face_anchor_half.value;
    const double cx = (die.x0 + die.x1) * half;
    const double cy = (die.y0 + die.y1) * half;
    if ((zp.first > cx && tp.first < die.x0) || (zp.first < cx && tp.first > die.x1))
        ++out.cross_ew;
    if ((zp.second > cy && tp.second < die.y0) || (zp.second < cy && tp.second > die.y1))
        ++out.cross_ns;
}

void score_array_net(
    const Engine& eng, const std::string& sheet, int shape_idx, double bx, double by,
    const std::optional<Box4>& die, const CrossNet& net,
    std::vector<std::tuple<double, double, double, double>>& jack_edges,
    DaughterArrayJackMetrics& out) {
    if (net.pins.size() > static_cast<std::size_t>(daughter_array_signal_pin_cap.value)) return;
    for (std::size_t i = 0; i < net.pins.size(); ++i) {
        const auto& p0 = eng.cross_parts[net.pins[i].part];
        if (p0.owner != CrossPart::Owner::Zone || p0.key != sheet) continue;
        const auto zp = array_zone_pin_xy(p0, net.pins[i], shape_idx, bx, by);
        if (!zp) continue;
        for (std::size_t j = 0; j < net.pins.size(); ++j) {
            if (j == i) continue;
            const auto& p1 = eng.cross_parts[net.pins[j].part];
            if (p1.owner == CrossPart::Owner::Zone && p1.key == sheet) continue;
            const auto tp = array_external_target_xy(eng, p1, net.pins[j]);
            if (!tp) continue;
            out.wirelength_mm += std::hypot(zp->first - tp->first, zp->second - tp->second);
            ++out.edges;
            if (die) record_array_axis_cross(*die, *zp, *tp, out);
            if (net.pins.size() == 2 && p1.owner == CrossPart::Owner::SomJack)
                jack_edges.emplace_back(zp->first, zp->second, tp->first, tp->second);
        }
    }
}

DaughterArrayJackMetrics daughter_array_jack_metrics(
    const Engine& eng, const std::string& sheet, int shape_idx, double bx, double by) {
    DaughterArrayJackMetrics out;
    if (!eng.in.project.daughter_mode) return out;
    const auto nit = eng.nets_by_sheet.find(sheet);
    if (nit == eng.nets_by_sheet.end()) return out;
    const auto die = array_block_bounds(eng, sheet, shape_idx, bx, by);
    std::vector<std::tuple<double, double, double, double>> jack_edges;
    for (const std::size_t idx : nit->second)
        score_array_net(eng, sheet, shape_idx, bx, by, die, eng.cross_nets[idx], jack_edges, out);
    for (std::size_t i = 0; i < jack_edges.size(); ++i) {
        const auto [ax0, ay0, ax1, ay1] = jack_edges[i];
        for (std::size_t j = i + 1; j < jack_edges.size(); ++j) {
            const auto [bx0, by0, bx1, by1] = jack_edges[j];
            if (segments_cross(ax0, ay0, ax1, ay1, bx0, by0, bx1, by1)) ++out.crossings;
        }
    }
    const double peak = static_cast<double>(std::max(out.cross_ew, out.cross_ns));
    out.orient_score_mm = out.wirelength_mm + daughter_array_peak_axis_weight_mm.value * peak;
    return out;
}

std::size_t daughter_array_total_crossings(const Engine& eng) {
    if (!eng.in.project.daughter_mode) return 0;
    const int policy = eng.plan.punch_free ? 1 : 0;
    const auto& shapes = eng.shape_sets[policy];
    std::size_t total = 0;
    for (const auto& b : eng.plan.interior_blocks) {
        const auto it = shapes.find(b.name);
        if (it == shapes.end()) continue;
        const bool is_array = std::any_of(it->second.begin(), it->second.end(), [](const Shape& s) {
            return !s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty();
        });
        if (!is_array) continue;
        total += daughter_array_jack_metrics(eng, b.name, b.shape_idx, b.x, b.y).crossings;
    }
    return total;
}

double daughter_array_total_orient_score(const Engine& eng) {
    if (!eng.in.project.daughter_mode) return 0.0;
    const int policy = eng.plan.punch_free ? 1 : 0;
    const auto& shapes = eng.shape_sets[policy];
    double total = 0.0;
    for (const auto& b : eng.plan.interior_blocks) {
        const auto it = shapes.find(b.name);
        if (it == shapes.end()) continue;
        const bool is_array = std::any_of(it->second.begin(), it->second.end(), [](const Shape& s) {
            return !s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty();
        });
        if (!is_array) continue;
        total += daughter_array_jack_metrics(eng, b.name, b.shape_idx, b.x, b.y).orient_score_mm;
    }
    return total;
}

}
