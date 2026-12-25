#include "pcb_checks_dfm_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace schgen {

namespace {

using namespace pcb_checks;
using namespace pcb_dfm_detail;

struct InnerGndPlanes {
    std::vector<std::string> cu_layers;
    std::map<std::string, std::size_t> cu_index;
    std::vector<bool> inner_gnd_plane;
    std::vector<std::vector<Box4>> gnd_plane_boxes;
    std::vector<std::vector<Box4>> gnd_void_boxes;
    bool has_any_inner_gnd = false;
};

std::pair<int, int> copper_layer_stack_key(const std::string& name, layout::Nm fallback_id) {
    if (name == "F.Cu") return {0, 0};
    if (name == "B.Cu") return {2, 0};
    const std::string prefix = "In";
    const std::string suffix = ".Cu";
    if (starts(name, prefix) && ends(name, suffix) && name.size() > prefix.size() + suffix.size()) {
        const std::string mid = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
        bool digits = !mid.empty();
        for (const char ch : mid) {
            if (!std::isdigit(static_cast<unsigned char>(ch))) {
                digits = false;
                break;
            }
        }
        if (digits) return {1, std::stoi(mid)};
    }
    return {1, static_cast<int>(fallback_id)};
}

bool zone_keepout_blocks_pour(const Sexpr& zone_node) {
    const SexprList* ko = child(zone_node, "keepout");
    if (!ko) return false;
    for (const Sexpr& sub : *ko) {
        if (!tag(sub, "copperpour")) continue;
        const SexprList* cp = list(sub);
        if (cp && cp->size() > 1 && try_str((*cp)[1]) == "not_allowed") return true;
    }
    return false;
}

std::optional<Box4> zone_outline_bbox(const Sexpr& zone_node) {
    std::optional<Box4> bbox;
    const SexprList* zl = list(zone_node);
    if (!zl) return bbox;
    for (const Sexpr& sub : *zl) {
        if (!tag(sub, "polygon") && !tag(sub, "filled_polygon")) continue;
        const SexprList* pts = child(sub, "pts");
        if (!pts) continue;
        for (const Sexpr& pt : *pts) {
            if (!tag(pt, "xy")) continue;
            const SexprList* xy_list = list(pt);
            double x = 0.0, y = 0.0;
            if (xy_list && xy_list->size() > 2 && try_num((*xy_list)[1], x) && try_num((*xy_list)[2], y)) {
                absorb_box(bbox, x, y);
            }
        }
    }
    return bbox;
}

void collect_gnd_void_boxes(const SexprList& root, InnerGndPlanes& planes) {
    const auto add_void_layer = [&](const std::string& lname, const Box4& bb) {
        if (lname == "*.Cu") {
            for (std::size_t idx = 1; idx + 1 < planes.cu_layers.size(); ++idx) {
                planes.gnd_void_boxes[idx].push_back(bb);
            }
            return;
        }
        const auto it = planes.cu_index.find(lname);
        if (it == planes.cu_index.end()) return;
        const std::size_t idx = it->second;
        if (idx > 0 && idx + 1 < planes.cu_layers.size()) {
            planes.gnd_void_boxes[idx].push_back(bb);
        }
    };
    for (const Sexpr& node : root) {
        if (!tag(node, "zone") || !zone_keepout_blocks_pour(node)) continue;
        const auto bb = zone_outline_bbox(node);
        if (!bb) continue;
        if (const SexprList* lay = child(node, "layer"); lay && lay->size() > 1) {
            add_void_layer(try_str((*lay)[1]), *bb);
        }
        if (const SexprList* lays = child(node, "layers")) {
            for (std::size_t k = 1; k < lays->size(); ++k) {
                add_void_layer(try_str((*lays)[k]), *bb);
            }
        }
    }
}

bool plane_covers_point(const InnerGndPlanes& planes, std::size_t p, double x, double y) {
    if (!planes.inner_gnd_plane[p]) return false;
    bool in_plane = false;
    for (const Box4& zb : planes.gnd_plane_boxes[p]) {
        if (contains(zb, x, y)) {
            in_plane = true;
            break;
        }
    }
    if (!in_plane) return false;
    for (const Box4& vb : planes.gnd_void_boxes[p]) {
        if (contains(vb, x, y)) return false;
    }
    return true;
}

bool any_inner_gnd_covers_point(const InnerGndPlanes& planes, double x, double y) {
    for (std::size_t p = 1; p + 1 < planes.cu_layers.size(); ++p) {
        if (plane_covers_point(planes, p, x, y)) return true;
    }
    return false;
}

void build_gnd_return_grid(const DfmBoardData& data, std::vector<ReturnPoint>& gnd_returns, DfmSpatialGrid& gnd_grid) {
    gnd_grid.init();
    for (const ViaRec& v : data.vias) {
        if (is_ground_net(v.net_name)) {
            const std::size_t gi = gnd_returns.size();
            gnd_returns.push_back({v.x, v.y});
            gnd_grid.insert(gi, {v.x, v.y, v.x, v.y});
        }
    }
    for (const PadRec& p : data.pads) {
        if (p.is_tht && is_ground_net(p.net_name)) {
            const std::size_t gi = gnd_returns.size();
            gnd_returns.push_back({p.x, p.y});
            gnd_grid.insert(gi, {p.x, p.y, p.x, p.y});
        }
    }
}

InnerGndPlanes build_inner_gnd_planes(const SexprList& root, const DfmBoardData& data) {
    InnerGndPlanes planes;
    auto cu_entries = data.cu_entries;
    std::sort(cu_entries.begin(), cu_entries.end(), [](const auto& a, const auto& b) {
        return copper_layer_stack_key(a.second, a.first) < copper_layer_stack_key(b.second, b.first);
    });
    for (const auto& entry : cu_entries) {
        if (planes.cu_index.count(entry.second) != 0) continue;
        planes.cu_index.emplace(entry.second, planes.cu_layers.size());
        planes.cu_layers.push_back(entry.second);
    }
    planes.inner_gnd_plane.assign(planes.cu_layers.size(), false);
    planes.gnd_plane_boxes.resize(planes.cu_layers.size());
    planes.gnd_void_boxes.resize(planes.cu_layers.size());
    if (planes.cu_layers.size() <= 2) return planes;
    std::vector<bool> has_gnd(planes.cu_layers.size(), false);
    std::vector<bool> has_non_gnd(planes.cu_layers.size(), false);
    for (const ZoneRec& z : data.zones) {
        if (z.net_key == 0) continue;
        const auto it = planes.cu_index.find(z.layer);
        if (it == planes.cu_index.end()) continue;
        const std::size_t idx = it->second;
        if (idx == 0 || idx + 1 >= planes.cu_layers.size()) continue;
        const std::string zname = data.net_names.count(z.net_key) ? data.net_names.at(z.net_key) : std::string{};
        if (is_ground_net(zname)) {
            has_gnd[idx] = true;
            planes.gnd_plane_boxes[idx].push_back(z.bbox);
        } else {
            has_non_gnd[idx] = true;
        }
    }
    collect_gnd_void_boxes(root, planes);
    for (std::size_t idx = 1; idx + 1 < planes.cu_layers.size(); ++idx) {
        planes.inner_gnd_plane[idx] = has_gnd[idx] && !has_non_gnd[idx];
        if (planes.inner_gnd_plane[idx]) planes.has_any_inner_gnd = true;
    }
    return planes;
}

void gather_via_pad_layers(DfmBoardData& data, const InnerGndPlanes& planes, const ViaRec& v,
                           const Box4& qb, double reach, double eps,
                           std::size_t side, const std::string& lname,
                           std::set<std::size_t>& active_indices, std::vector<std::size_t>& cand) {
    const auto it = planes.cu_index.find(lname);
    if (it == planes.cu_index.end()) return;
    data.pad_side_grid[side].query(qb, cand);
    for (const std::size_t pi : cand) {
        const PadRec& p = data.pads[pi];
        if (!p.is_smd || p.net_key != v.net_key) continue;
        if (pad_anchors_point(p, v.x, v.y, reach, eps)) {
            active_indices.insert(it->second);
            break;
        }
    }
}

bool via_shares_reference_plane(DfmBoardData& data, const InnerGndPlanes& planes,
                                const ViaRec& v, double anchor_tol, double eps,
                                std::vector<std::size_t>& cand) {
    if (planes.cu_layers.size() <= 2) return false;
    const double reach = v.size / 2.0 + anchor_tol;
    const Box4 qb{v.x - reach, v.y - reach, v.x + reach, v.y + reach};
    std::set<std::size_t> active_indices;
    data.seg_grid.query(qb, cand);
    for (const std::size_t si : cand) {
        const SegRec& s = data.segs[si];
        if (s.net_key != v.net_key) continue;
        if (point_segment_dist(v.x, v.y, s.x0, s.y0, s.x1, s.y1, eps) > reach) continue;
        const auto it = planes.cu_index.find(s.layer);
        if (it == planes.cu_index.end()) return false;
        active_indices.insert(it->second);
    }
    if (v.on_front) gather_via_pad_layers(data, planes, v, qb, reach, eps, 0, "F.Cu", active_indices, cand);
    if (v.on_back) gather_via_pad_layers(data, planes, v, qb, reach, eps, 1, "B.Cu", active_indices, cand);
    if (active_indices.size() < 2) return false;
    for (std::size_t p = 1; p + 1 < planes.cu_layers.size(); ++p) {
        if (!plane_covers_point(planes, p, v.x, v.y)) continue;
        bool all_adjacent = true;
        for (const std::size_t lay_idx : active_indices) {
            if (lay_idx + 1 != p && lay_idx != p + 1) {
                all_adjacent = false;
                break;
            }
        }
        if (all_adjacent) return true;
    }
    return false;
}

std::string format_gnd_return_dist(double dist, int d_mm) {
    return std::isfinite(dist) ? f(dist, d_mm) + "mm" : std::string("none");
}

void audit_return_paths(const SexprList& root, DfmBoardData& data, const PcbDfmPolicy& policy,
                        PcbDfmAuditResult& res, double eps, int d_mm) {
    std::vector<ReturnPoint> gnd_returns;
    DfmSpatialGrid gnd_grid;
    build_gnd_return_grid(data, gnd_returns, gnd_grid);
    const InnerGndPlanes planes = build_inner_gnd_planes(root, data);
    const double anchor_tol = dfm_anchor_tol_mm.value;
    std::vector<std::size_t> cand;
    for (const ViaRec& v : data.vias) {
        if (v.net_key == 0 || !v.spans_multiple || is_ground_net(v.net_name) || is_power_net(v.net_name)) continue;
        if (planes.has_any_inner_gnd && !any_inner_gnd_covers_point(planes, v.x, v.y)) continue;
        if (via_shares_reference_plane(data, planes, v, anchor_tol, eps, cand)) continue;
        const double dist = nearest_return_dist(v.x, v.y, gnd_returns, gnd_grid);
        if (dist > policy.hs_return_via_max_mm + eps) {
            ++res.hs_return_via_far_count;
            res.warnings.push_back("signal layer-transition via(" + v.net_name + ") @" + f(v.x, d_mm) + "," +
                                   f(v.y, d_mm) + " nearest GND return=" + format_gnd_return_dist(dist, d_mm) +
                                   " > " + f(policy.hs_return_via_max_mm, d_mm) + "mm");
        }
    }
    for (const CapRec& cap : data.decaps) {
        const double dist = nearest_return_dist(cap.gnd_x, cap.gnd_y, gnd_returns, gnd_grid);
        if (dist > policy.cap_gnd_via_max_mm + eps) {
            ++res.cap_gnd_via_far_count;
            res.warnings.push_back("decoupling cap " + cap.ref + " (" + cap.power_net + ") GND pad nearest GND return=" +
                                   format_gnd_return_dist(dist, d_mm) + " > " + f(policy.cap_gnd_via_max_mm, d_mm) + "mm");
        }
    }
}

}

PcbDfmAuditResult check_pcb_dfm(const Sexpr& routed_pcb, const PcbDfmPolicy& policy) {
    if (!tag(routed_pcb, "kicad_pcb")) {
        throw std::runtime_error("check_pcb_dfm: kicad_pcb root required");
    }
    const SexprList& root = *list(routed_pcb);
    const double eps = dfm_geom_eps_mm.value;
    const int d_mm = static_cast<int>(layout::nearest_nm(dfm_report_decimals.value) / layout::nearest_nm(1.0));
    const int d_ang = static_cast<int>(layout::nearest_nm(dfm_angle_decimals.value) / layout::nearest_nm(1.0));

    PcbDfmAuditResult res;
    DfmBoardData data;
    parse_dfm_board_data(root, data);
    res.vias_checked = static_cast<int>(data.vias.size());
    res.pads_checked = static_cast<int>(data.pads.size());
    build_dfm_grids(data);

    audit_via_pad_dams_and_vip(data, policy, res, eps, d_mm);
    parse_dfm_segments(root, data, res, eps, d_mm);
    audit_segment_angles_and_stubs(data, policy, res, eps, d_mm, d_ang);
    audit_silk_and_refdes(routed_pcb, root, data, policy, res, eps, d_mm);
    audit_return_paths(root, data, policy, res, eps, d_mm);
    audit_annular_rings(data, policy, res, eps, d_mm);
    audit_hole_to_hole(data, policy, res, eps, d_mm);

    res.ok = res.errors.empty();
    return res;
}

std::string format_pcb_dfm_report(const PcbDfmAuditResult& r) {
    std::ostringstream out;
    out << "MICROSCOPIC DFM AUDIT: " << (r.ok ? "PASS" : "FAIL") << "\n"
        << "  inspected: vias=" << r.vias_checked
        << " pads=" << r.pads_checked
        << " segments=" << r.segments_checked << "\n"
        << "  mask_dam_slivers=" << r.mask_dam_sliver_count
        << " clean_vip=" << r.clean_vip_count
        << " shallow_vip=" << r.shallow_vip_count
        << " pad_straddles=" << r.pad_straddle_count << "\n"
        << "  acute_angles=" << r.acute_angle_count
        << " zero_len_segments=" << r.zero_length_segment_count
        << " micro_stubs=" << r.micro_stub_count << "\n"
        << "  silk_over_via=" << r.silk_over_via_count
        << " silk_over_pad=" << r.silk_over_pad_count
        << " silk_over_edge=" << r.silk_over_edge_count
        << " refdes_overlaps=" << r.refdes_overlap_count << "\n"
        << "  hs_return_via_far=" << r.hs_return_via_far_count
        << " cap_gnd_via_far=" << r.cap_gnd_via_far_count << "\n"
        << "  annular_ring_fails=" << r.annular_ring_fail_count
        << " hole_to_hole_fails=" << r.hole_to_hole_fail_count << "\n";
    if (!r.errors.empty()) {
        out << "  ERRORS (" << r.errors.size() << "):\n";
        for (const std::string& e : r.errors) out << "    ERROR: " << e << "\n";
    }
    if (!r.warnings.empty()) {
        out << "  WARNINGS (" << r.warnings.size() << "):\n";
        for (const std::string& w : r.warnings) out << "    WARN: " << w << "\n";
    }
    return out.str();
}

}
