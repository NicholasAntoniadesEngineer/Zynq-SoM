#include "pcb_checks_dfm_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::pcb_dfm_detail {

using namespace pcb_checks;

namespace {

void gather_via_pad_candidates(DfmBoardData& data, const ViaRec& v, const Box4& query_b,
                               std::vector<std::uint32_t>& pad_seen, std::uint32_t& via_gen,
                               std::vector<std::size_t>& side_cand, std::vector<std::size_t>& cand) {
    cand.clear();
    ++via_gen;
    if (via_gen == 0) {
        std::fill(pad_seen.begin(), pad_seen.end(), 0);
        via_gen = 1;
    }
    auto gather_side = [&](std::size_t side) {
        data.pad_side_grid[side].query(query_b, side_cand);
        for (const std::size_t pi : side_cand) {
            if (pad_seen[pi] != via_gen) {
                pad_seen[pi] = via_gen;
                cand.push_back(pi);
            }
        }
    };
    if (v.on_front) gather_side(0);
    if (v.on_back) gather_side(1);
}

void check_via_foreign_pad(const ViaRec& v, const PadRec& p, bool via_power, double vr,
                           const PcbDfmPolicy& policy, PcbDfmAuditResult& res, double eps, int d_mm) {
    if (p.net_key == 0) return;
    const double s = pad_sdf(p, v.x, v.y, eps);
    const double foreign_gap = s - vr;
    const double req_dam = (via_power || is_power_class(p.net_name))
        ? policy.power_foreign_mask_dam_mm
        : policy.foreign_mask_dam_mm;
    if (foreign_gap < req_dam - eps) {
        ++res.mask_dam_sliver_count;
        res.errors.push_back("foreign mask dam sliver: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," +
                             f(v.y, d_mm) + " gap=" + f(foreign_gap, d_mm) + "mm < " +
                             f(req_dam, d_mm) + "mm to " + p.ref + "." + p.pad_num +
                             "(" + p.net_name + ")");
    }
}

void check_via_same_net_smd_pad(const ViaRec& v, const PadRec& p, double vr,
                                const PcbDfmPolicy& policy, PcbDfmAuditResult& res, double eps, int d_mm) {
    const double s = pad_sdf(p, v.x, v.y, eps);
    if (s > 0.0) {
        const double rim_gap = s - vr;
        if (rim_gap > eps && rim_gap < policy.mask_dam_mm - eps) {
            ++res.mask_dam_sliver_count;
            res.errors.push_back("mask dam sliver: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                 " gap=" + f(rim_gap, d_mm) + "mm < " + f(policy.mask_dam_mm, d_mm) + "mm to " +
                                 p.ref + "." + p.pad_num);
        } else if (rim_gap <= eps) {
            ++res.pad_straddle_count;
            res.errors.push_back("VIP pad-straddle: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                 " straddles " + p.ref + "." + p.pad_num);
        }
        return;
    }
    const double rim_inset = -s - vr;
    if (rim_inset >= policy.vip_edge_inset_mm - eps) {
        ++res.clean_vip_count;
    } else if (rim_inset >= -eps) {
        ++res.shallow_vip_count;
        res.warnings.push_back("shallow VIP: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                               " inset=" + f(rim_inset, d_mm) + "mm < " + f(policy.vip_edge_inset_mm, d_mm) +
                               "mm inside " + p.ref + "." + p.pad_num);
    } else {
        ++res.pad_straddle_count;
        res.errors.push_back("VIP pad-straddle: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                             " overhang=" + f(-rim_inset, d_mm) + "mm beyond " + p.ref + "." + p.pad_num);
    }
}

void check_vertex_acute_angles(layout::Point pt, const std::vector<layout::Point>& nbrs,
                               const std::string& layer, const std::string& nname,
                               double acute_limit, PcbDfmAuditResult& res, double eps, int d_mm, int d_ang) {
    const double px = layout::to_mm(pt.x);
    const double py = layout::to_mm(pt.y);
    for (std::size_t i = 0; i < nbrs.size(); ++i) {
        const double ux = layout::to_mm(nbrs[i].x - pt.x);
        const double uy = layout::to_mm(nbrs[i].y - pt.y);
        const double lu = std::hypot(ux, uy);
        if (lu <= eps) continue;
        for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
            const double vx = layout::to_mm(nbrs[j].x - pt.x);
            const double vy = layout::to_mm(nbrs[j].y - pt.y);
            const double lv = std::hypot(vx, vy);
            if (lv <= eps) continue;
            const double cos_t = std::clamp((ux * vx + uy * vy) / (lu * lv), -1.0, 1.0);
            const double deg = std::acos(cos_t) * dfm_rad_to_deg.value;
            if (deg < acute_limit) {
                ++res.acute_angle_count;
                res.errors.push_back("acute copper angle (" + f(deg, d_ang) + " deg) on " + layer +
                                     " net=" + nname + " @" + f(px, d_mm) + "," + f(py, d_mm));
            }
        }
    }
}

bool is_stub_anchored_by_via_or_pad(DfmBoardData& data, const std::string& layer, layout::Nm nk,
                                    double px, double py, double anchor_tol, double eps,
                                    std::vector<std::size_t>& cand) {
    data.via_grid.query({px - anchor_tol, py - anchor_tol, px + anchor_tol, py + anchor_tol}, cand);
    for (const std::size_t vi : cand) {
        const ViaRec& v = data.vias[vi];
        if (v.net_key != nk || !via_touches_layer(v, layer)) continue;
        if (std::hypot(v.x - px, v.y - py) <= v.size / 2.0 + anchor_tol) return true;
    }
    const int side_hint = layer == "F.Cu" ? 0 : (layer == "B.Cu" ? 1 : -1);
    if (side_hint >= 0) {
        data.pad_side_grid[static_cast<std::size_t>(side_hint)].query(
            {px - anchor_tol, py - anchor_tol, px + anchor_tol, py + anchor_tol}, cand);
        for (const std::size_t pi : cand) {
            const PadRec& p = data.pads[pi];
            if (p.net_key != nk || !pad_touches_layer(p, layer)) continue;
            if (pad_anchors_point(p, px, py, anchor_tol, eps)) return true;
        }
        return false;
    }
    for (const PadRec& p : data.pads) {
        if (p.is_tht && p.net_key == nk && pad_anchors_point(p, px, py, anchor_tol, eps)) return true;
    }
    return false;
}

bool is_stub_anchored_by_zone_or_seg(DfmBoardData& data, const std::string& layer, layout::Nm nk,
                                     layout::Point pt, double px, double py,
                                     double anchor_tol, double tjunc_tol, double eps,
                                     std::vector<std::size_t>& cand) {
    for (const ZoneRec& z : data.zones) {
        if (z.net_key == nk && z.layer == layer && contains(grow_box(z.bbox, anchor_tol), px, py)) return true;
    }
    data.seg_grid.query({px - tjunc_tol, py - tjunc_tol, px + tjunc_tol, py + tjunc_tol}, cand);
    for (const std::size_t si : cand) {
        const SegRec& s = data.segs[si];
        if (s.net_key != nk || s.layer != layer) continue;
        const layout::Point sp0{layout::nearest_nm(s.x0), layout::nearest_nm(s.y0)};
        const layout::Point sp1{layout::nearest_nm(s.x1), layout::nearest_nm(s.y1)};
        if (sp0 == pt || sp1 == pt) continue;
        const double dx = s.x1 - s.x0;
        const double dy = s.y1 - s.y0;
        const double len = std::hypot(dx, dy);
        if (len <= 2.0 * tjunc_tol + eps) continue;
        const double t = ((px - s.x0) * dx + (py - s.y0) * dy) / (len * len);
        const double t_margin = tjunc_tol / len;
        if (t <= t_margin || t >= 1.0 - t_margin) continue;
        const double dist = std::hypot(px - (s.x0 + t * dx), py - (s.y0 + t * dy));
        if (dist <= tjunc_tol + eps) return true;
    }
    return false;
}

}

void audit_via_pad_dams_and_vip(DfmBoardData& data, const PcbDfmPolicy& policy,
                                PcbDfmAuditResult& res, double eps, int d_mm) {
    std::vector<std::size_t> cand;
    std::vector<std::size_t> side_cand;
    std::vector<std::uint32_t> pad_seen(data.pads.size(), 0);
    std::uint32_t via_gen = 0;
    const double max_dam = std::max({policy.mask_dam_mm, policy.foreign_mask_dam_mm, policy.power_foreign_mask_dam_mm});
    for (const ViaRec& v : data.vias) {
        if (v.net_key == 0 || v.size <= 0.0) continue;
        const double vr = v.size / 2.0;
        const double reach = vr + max_dam + eps;
        const Box4 query_b{v.x - reach, v.y - reach, v.x + reach, v.y + reach};
        gather_via_pad_candidates(data, v, query_b, pad_seen, via_gen, side_cand, cand);
        const bool via_power = is_power_class(v.net_name);
        for (const std::size_t pi : cand) {
            const PadRec& p = data.pads[pi];
            if (!((v.on_front && p.on_front) || (v.on_back && p.on_back))) continue;
            if (p.net_key != v.net_key) {
                check_via_foreign_pad(v, p, via_power, vr, policy, res, eps, d_mm);
                continue;
            }
            if (p.is_smd) check_via_same_net_smd_pad(v, p, vr, policy, res, eps, d_mm);
        }
    }
}

void audit_segment_angles_and_stubs(DfmBoardData& data, const PcbDfmPolicy& policy,
                                    PcbDfmAuditResult& res, double eps, int d_mm, int d_ang) {
    std::vector<std::size_t> cand;
    const double anchor_tol = dfm_anchor_tol_mm.value;
    const double tjunc_tol = dfm_tjunc_tol_mm.value;
    const double acute_limit = policy.acute_angle_deg - policy.acute_angle_eps_deg;
    for (const auto& [ln, graph] : data.adj) {
        const std::string& layer = ln.first;
        const layout::Nm nk = ln.second;
        const std::string nname = data.net_names.count(nk) ? data.net_names.at(nk) : std::string{};
        for (const auto& [pt, raw_nbrs] : graph) {
            std::vector<layout::Point> nbrs = raw_nbrs;
            std::sort(nbrs.begin(), nbrs.end(), PointLess{});
            nbrs.erase(std::unique(nbrs.begin(), nbrs.end()), nbrs.end());
            const double px = layout::to_mm(pt.x);
            const double py = layout::to_mm(pt.y);
            if (nbrs.size() >= 2) {
                check_vertex_acute_angles(pt, nbrs, layer, nname, acute_limit, res, eps, d_mm, d_ang);
            }
            if (nbrs.size() == 1) {
                const bool anchored =
                    is_stub_anchored_by_via_or_pad(data, layer, nk, px, py, anchor_tol, eps, cand) ||
                    is_stub_anchored_by_zone_or_seg(data, layer, nk, pt, px, py, anchor_tol, tjunc_tol, eps, cand);
                if (!anchored) {
                    ++res.micro_stub_count;
                    res.errors.push_back("dangling micro-stub on " + layer + " net=" + nname +
                                         " @" + f(px, d_mm) + "," + f(py, d_mm));
                }
            }
        }
    }
}

void audit_annular_rings(const DfmBoardData& data, const PcbDfmPolicy& policy,
                         PcbDfmAuditResult& res, double eps, int d_mm) {
    for (const ViaRec& v : data.vias) {
        const double annular = (v.size - v.drill) / 2.0;
        if (v.drill <= 0.0 || annular < policy.min_annular_ring_mm - eps) {
            ++res.annular_ring_fail_count;
            res.errors.push_back("annular ring fail: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                 " ring=" + f(annular, d_mm) + "mm < " + f(policy.min_annular_ring_mm, d_mm) + "mm");
        }
    }
}

void audit_hole_to_hole(const DfmBoardData& data, const PcbDfmPolicy& policy,
                        PcbDfmAuditResult& res, double eps, int d_mm) {
    DfmSpatialGrid hole_grid;
    hole_grid.init();
    double max_hole_r = 0.0;
    for (std::size_t i = 0; i < data.holes.size(); ++i) {
        const double r = data.holes[i].drill / 2.0;
        if (r > max_hole_r) max_hole_r = r;
        hole_grid.insert(i, {data.holes[i].x - r, data.holes[i].y - r, data.holes[i].x + r, data.holes[i].y + r});
    }
    std::vector<std::size_t> cand;
    for (std::size_t i = 0; i < data.holes.size(); ++i) {
        const HoleRec& a = data.holes[i];
        const double reach = a.drill / 2.0 + max_hole_r + policy.hole_to_hole_mm + eps;
        hole_grid.query({a.x - reach, a.y - reach, a.x + reach, a.y + reach}, cand);
        for (const std::size_t j : cand) {
            if (j <= i) continue;
            const HoleRec& b = data.holes[j];
            const double gap = std::hypot(a.x - b.x, a.y - b.y) - (a.drill / 2.0 + b.drill / 2.0);
            if (gap < policy.hole_to_hole_mm - eps) {
                ++res.hole_to_hole_fail_count;
                res.errors.push_back("hole-to-hole fail: " + a.label + " vs " + b.label +
                                     " gap=" + f(gap, d_mm) + "mm < " + f(policy.hole_to_hole_mm, d_mm) + "mm");
            }
        }
    }
}

}
