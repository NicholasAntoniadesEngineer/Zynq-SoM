#include "pcb_escape_internal.hpp"
#include "schgen/output_precision.hpp"
#include "schgen/ladder_stub_rule.hpp"
#include "schgen/land_spacing.hpp"
#include <limits>
#include <numeric>

namespace schgen {
namespace {
using namespace pcb_escape;
using ladder_stub_constants::track_foreign_clearance;
using CopperObstacle = std::tuple<double, double, double, double, double, std::string>;
using Hole = std::tuple<double, double, double, std::string>;
struct Obstacles {
    std::vector<CopperObstacle> front, back, same;
    std::vector<Hole> holes;
};
struct Via : SeatVia {
    std::string role = "stitch";
};
struct Member {
    std::string pad, net, klass;
    double u, v;
    int rank;
};
struct Job {
    int rank;
    std::string ref;
    double first;
    std::vector<Member> members;
};
using Through = std::vector<std::vector<std::string>>;
Through through_pads(const PcbCheckModel &m) {
    Through out(m.insts.size());
    for (std::size_t i = 0; i < m.insts.size(); ++i)
        if (m.insts[i].mod)
            for (const auto &p : m.insts[i].mod->pads)
                if (std::get<1>(p) == "thru_hole" || std::get<1>(p) == "np_thru_hole")
                    out[i].push_back(std::get<0>(p));
    return out;
}
std::vector<std::size_t> sorted_instances(const PcbCheckModel &m) {
    std::vector<std::size_t> v(m.insts.size());
    std::iota(v.begin(), v.end(), 0);
    std::stable_sort(v.begin(), v.end(),
                     [&](auto a, auto b) { return m.insts[a].ref < m.insts[b].ref; });
    return v;
}
Obstacles collect_obstacles(const PcbEscapeInput &input, const PcbCheckInstance &inst, Box4 region,
                            const std::vector<std::size_t> &sorted, const Through &through) {
    Obstacles obs;
    const auto &m = input.model();
    for (auto i : sorted) {
        const auto &oi = m.insts[i];
        const auto &boxes = input.geometry().geometry_at(i).pad_boxes;
        std::set<std::string> thru(through[i].begin(), through[i].end());
        for (const auto &[pad, bb] : boxes) {
            const auto net = net_name(oi, pad), label = oi.ref + "(" + oi.sheet + ")." + pad;
            auto cls = m.netclass_of.find(net);
            double rule = net_clearance_rule(cls != m.netclass_of.end() && cls->second == "POWER");
            auto b = board_box_to_uv(inst.x, inst.y, inst.rotation, bb);
            int bucket =
                obstacle_bucket(region.x0, region.y0, region.x1, region.y1, b.x0, b.y0, b.x1, b.y1,
                                oi.ref == inst.ref, net == "GND", oi.side == inst.side);
            if (!bucket)
                continue;
            (bucket == 1   ? obs.same
             : bucket == 2 ? obs.front
                           : obs.back)
                .emplace_back(b.x0, b.y0, b.x1, b.y1, rule, label);
            if (thru.count(pad)) {
                auto [u, v, r] = obstacle_hole(b.x0, b.y0, b.x1, b.y1);
                obs.holes.emplace_back(u, v, r, label);
            }
        }
    }
    return obs;
}
std::vector<std::tuple<double, double, std::string>> ground_pads(const PcbCheckInstance &inst,
                                                                 const Connector &c, QuantizationCounts* counts) {
    std::vector<std::tuple<double, double, std::string>> out;
    for (const auto &[pad, n] : inst.pad_nets)
        if (n.first > 0 && n.second == "GND") {
            auto p = c.pads.find(pad);
            if (p != c.pads.end())
                out.emplace_back(escape_ground_precision4dp(p->second.first, counts),
                                 escape_ground_precision4dp(p->second.second, counts), pad);
        }
    std::sort(out.begin(), out.end());
    return out;
}
void self_check(const PcbCheckModel &m, const std::map<std::string, Connector> &conns,
                const std::map<std::string, std::vector<Via>> &by_conn,
                const std::map<std::string, std::vector<EscapeLadderSeg>> &ladders, Box4 zone,
                QuantizationCounts* counts) {
    for (const auto &[ref, vias] : by_conn) {
        const auto &c = conns.at(ref);
        const auto &inst = m.insts[c.index];
        std::vector<std::tuple<double, double, double>> vr;
        for (const auto &v : vias)
            vr.emplace_back(v.u, v.v, v.dia);
        std::vector<std::tuple<double, double, double, double, double, std::string>> sr;
        for (const auto &s : ladders.at(ref))
            sr.emplace_back(s.ax, s.ay, s.bx, s.by, s.w, s.role);
        std::vector<std::pair<double, double>> pr;
        for (const auto &[u, v, pad] : ground_pads(inst, c, counts)) {
            (void)pad;
            pr.emplace_back(u, v);
        }
        auto check = escape_ladder_connected(vr, sr, pr, c.contacts.half_w, c.contacts.half_h);
        if (check.via_seg_components != 1)
            throw PcbEscapeError(ref + ": LAW-0 self-check FAILED — ladder+vias form " +
                                 std::to_string(check.via_seg_components) +
                                 " components, expected 1");
        for (const auto &v : vias) {
            auto [x, y] = board(inst, v.u, v.v);
            if (!via_in_escape_region(x, y, zone, .5))
                throw PcbEscapeError(ref + ": via at (" + f(x, 2) + "," + f(y, 2) +
                                     ") outside the escape region " + box_repr(zone) +
                                     " (+0.5 margin)");
        }
        if (check.pad_stubs < 2)
            throw PcbEscapeError(ref + ": only " + std::to_string(check.pad_stubs) +
                                 " GND-pad stub(s) — rule is >= 2 per remediated connector");
    }
}
const std::string under_module_basis = "SoM rail bypass — function requires under-SoM adjacency (ADD-don't-relocate)";
std::vector<PcbEscapeCoexistence> coexistence(const PcbEscapeInput &input,
                                              const std::map<std::string, Connector> &conns,
                                              const std::vector<SeatLedger> &ledger,
                                              const std::vector<std::size_t> &sorted) {
    std::vector<PcbEscapeCoexistence> out;
    std::set<std::string> escal;
    for (const auto &e : ledger)
        if (e.kind == "split_u" || e.kind == "split_row")
            escal.insert(e.conn);
    for (const auto &[ref, c] : conns) {
        const auto &inst = input.model().insts[c.index];
        const auto &g = c.contacts;
        const auto region = coexistence_region(g.span_u, g.row_v, g.half_h, lane_handle, .50);
        for (auto i : sorted) {
            const auto &oi = input.model().insts[i];
            if (oi.side == inst.side || oi.ref == inst.ref)
                continue;
            const auto &boxes = input.geometry().geometry_at(i).pad_boxes;
            if (!std::any_of(boxes.begin(), boxes.end(), [&](const auto &b) {
                    return coexistence_box_hit(inst.x, inst.y, inst.rotation, b.second,
                                               region.first, region.second);
                }))
                continue;
            std::string verdict = "STAY", basis;
            if (oi.under_module) {
                basis = under_module_basis;
            } else if (oi.escape_basis) {
                basis = *oi.escape_basis;
                if (oi.escape_escalates && escal.count(ref))
                    verdict = "CONSTRAINT";
            } else
                basis = "foreign L4 stray inside the escape region but outside every live via "
                        "window this build — re-derived every build; becomes EVICT (consumer: "
                        "bottom-channel-keepout unit) only on a proven window closure";
            out.push_back({ref, oi.ref, oi.sheet, verdict, basis});
        }
    }
    return out;
}
} // namespace

PcbEscapeCopperResult build_pcb_escape_copper(const PcbEscapeInput &input, QuantizationCounts* counts) {
    using namespace pcb_escape;
    const auto &m = input.model();
    auto gn = m.net_numbers.find("GND");
    if (gn == m.net_numbers.end() || !gn->second)
        throw PcbEscapeError(
            "net 'GND' absent from the model net table — refusing to emit net-0 copper (LAW 0)");
    const auto conn_indices = connectors(m);
    std::vector<std::string> names;
    for (const auto &[ref, i] : conn_indices) {
        (void)i;
        names.push_back(ref);
    }
    if (names.empty() || std::set<std::string>(names.begin(), names.end()) != m.module_connectors)
        throw PcbEscapeError("expected the 3 DF40 receptacles (som_j1/2/3), found " +
                             list_repr(names));
    PcbEscapeCopperResult out;
    auto &meta = out.meta;
    meta.v1 = input.return_path();
    std::map<std::string, std::vector<ReturnPathViolation>> failing;
    for (const auto &v : meta.v1.violations)
        failing[v.ref].push_back(v);
    if (!input.keepout() && !m.daughter_mode)
        throw PcbEscapeError("model has no SoM keepout — escape region underivable");
    meta.plane = canonical_plane_rect(m.origin_x, m.origin_y, m.board_w, m.board_h, .5, counts);
    const auto zone = input.keepout() ? grow_rect(*input.keepout(), 2.) : meta.plane;
    if (!rect_covers(meta.plane, zone))
        throw PcbEscapeError("the canonical In1 GND plane " + box_repr(meta.plane) +
                             " does not cover the escape region " + box_repr(zone) +
                             " — the return stitching has no plane to land on (GAP1 geometry "
                             "changed; re-derive deliberately)");
    std::vector<Box4> escape_corridors;
    if (!input.keepout()) {
        for (const auto &[ref, idx] : conn_indices) {
            (void)ref;
            const auto &c_inst = m.insts[idx];
            if (c_inst.mod)
                escape_corridors.push_back(pcb_escape_corridor_board(
                    *c_inst.mod, c_inst.x, c_inst.y, c_inst.rotation, counts));
        }
    } else {
        escape_corridors.push_back(zone);
    }
    const auto in_escape_zone = [&](double x, double y) {
        return std::any_of(escape_corridors.begin(), escape_corridors.end(),
                           [&](const Box4 &c) { return point_in_rect(x, y, c); });
    };
    const auto hits_escape_zone = [&](const Box4 &b) {
        return std::any_of(escape_corridors.begin(), escape_corridors.end(),
                           [&](const Box4 &c) { return rects_intersect_open(b, c); });
    };
    for (std::size_t i = 0; i < m.insts.size(); ++i) {
        const auto &oi = m.insts[i];
        const IsolationFact *isolation = part_fact_for(m.isolation, oi.value, oi.footprint);
        if (!isolation)
            continue;
        auto vr = isolation_void_rect(input.geometry().body_at(i), isolation->margin_mm, counts);
        auto label = "ethernet_isolation_void_" + oi.ref;
        meta.voids_checked.push_back(label);
        if (hits_escape_zone(vr))
            throw PcbEscapeError(
                "In1 plane VOID " + label + " " + box_repr(vr) + " intersects the escape region " +
                box_repr(zone) +
                " — the return plane under the DF40 field would be perforated (a placement wave "
                "moved the ethernet media parts under the SoM?); fail loud");
    }
    auto sorted = sorted_instances(m);
    auto through = through_pads(m);
    std::vector<std::string> barrels;
    for (auto i : sorted) {
        const auto &oi = m.insts[i];
        if (through[i].empty())
            continue;
        const auto &boxes = input.geometry().geometry_at(i).pad_boxes;
        for (const auto &pad : through[i]) {
            auto net = net_name(oi, pad);
            if (net == "GND")
                continue;
            auto it = boxes.find(pad);
            if (it == boxes.end())
                continue;
            auto [x, y] = rect_center(it->second);
            if (in_escape_zone(x, y))
                barrels.push_back(oi.ref + "." + pad + " (" + (net.empty() ? "no-net" : net) +
                                  ") at (" + f(x, 2) + "," + f(y, 2) + ")");
        }
    }
    if (!barrels.empty())
        throw PcbEscapeError(
            "foreign thru/NPTH barrel(s) inside the ESCAPE REGION " + box_repr(zone) + ": " +
            list_repr(barrels) +
            " — the documented future path is an octagonal carve-out (r = hole/2 + 0.2 + 0.1); it "
            "is NOT implemented because the precondition holds on every measured build; fail loud "
            "instead of silently emitting an unproven fill");
    const auto conns = prepare_connectors(m, counts);
    std::map<std::string, Obstacles> obstacles;
    std::map<std::string, std::vector<Via>> by_conn;
    std::vector<Job> jobs;
    for (const auto &[ref, violations] : failing) {
        auto ci = conns.find(ref);
        if (ci == conns.end())
            throw PcbEscapeError("return-path connector missing from placed model: " + ref);
        const auto &c = ci->second;
        std::map<std::string, Member> by_pad;
        std::vector<std::pair<double, std::string>> pts;
        std::vector<double> us;
        for (const auto &v : violations) {
            auto pos = c.pads.find(v.pad);
            if (pos == c.pads.end())
                throw PcbEscapeError(ref + ": return-path pad missing from footprint: " + v.pad);
            auto [u, w] = pos->second;
            const auto &cl = input.classify(v.net);
            by_pad[v.pad] = {v.pad, v.net, cl.klass, u, w, cl.rank()};
            pts.emplace_back(u, v.pad);
            us.push_back(u);
            meta.triage[ref + "." + v.pad] = cl;
        }
        std::set<double> rounded_us;
        for (double u : us) rounded_us.insert(escape_scan_precision3dp(u, counts));
        auto region = obstacle_scan_region({rounded_us.begin(), rounded_us.end()}, 6.);
        obstacles.emplace(ref, collect_obstacles(input, m.insts[c.index], region, sorted, through));
        for (const auto &band : band_cover(pts, construct_reach(radius, c.contacts.row_v), counts)) {
            Job j{2, ref, band.front().first, {}};
            for (const auto &[u, pad] : band) {
                (void)u;
                j.members.push_back(by_pad.at(pad));
                j.rank = std::min(j.rank, by_pad.at(pad).rank);
            }
            jobs.push_back(std::move(j));
        }
    }
    std::stable_sort(jobs.begin(), jobs.end(), [](const auto &a, const auto &b) {
        return std::tie(a.rank, a.ref, a.first) < std::tie(b.rank, b.ref, b.first);
    });
    for (const auto &job : jobs) {
        const auto &ref = job.ref;
        auto &obs = obstacles.at(ref);
        const auto &g = conns.at(ref).contacts;
        std::vector<std::tuple<std::string, double, double>> members;
        std::vector<std::string> pads, nets;
        for (const auto &v : job.members) {
            members.emplace_back(v.pad, v.u, v.v);
            pads.push_back(v.pad);
            nets.push_back(v.net);
        }
        auto result = seat_band(members, obs.front, obs.back, obs.same, obs.holes, g.row_v,
                                g.half_h, ladder(), clear(), track_foreign_clearance.value, radius, lattice, ref, 0, counts);
        meta.ledger.insert(meta.ledger.end(), result.ledger.begin(), result.ledger.end());
        if (result.vias.empty()) {
            auto audit = result.audit;
            if (audit.size() > 40) {
                std::vector<std::string> trimmed(audit.begin(), audit.begin() + 20);
                trimmed.insert(trimmed.end(), audit.end() - 20, audit.end());
                audit = std::move(trimmed);
            }
            throw PcbEscapeError(
                ref + ": no feasible stitch-via seat for contacts " + list_repr(pads) + " (nets " +
                list_repr(nets) +
                ") at R_CONSTRUCT=1.8; candidate audit (last 40): " + list_repr(audit) +
                " — remedy is the queued bottom-channel-keepout unit (move the blocking B.Cu "
                "strays in a reviewed byte-diff wave), never a threshold relax");
        }
        std::vector<std::pair<double, double>> sites;
        for (const auto &seat : result.vias) {
            Via v;
            static_cast<SeatVia &>(v) = seat;
            by_conn[ref].push_back(v);
            sites.emplace_back(v.u, v.v);
            obs.holes.emplace_back(v.u, v.v, v.drill / 2, "escape-via " + ref);
        }
        for (const auto &v : job.members)
            meta.coverage_mm[ref][v.pad] = min_hypot_to_points(v.u, v.v, sites);
    }
    for (auto &[ref, vias] : by_conn) {
        if (vias.size() >= 2)
            continue;
        const auto base = vias.front();
        auto &obs = obstacles.at(ref);
        auto u = escape_redundancy_u(base.u, base.v, base.dia, base.drill, obs.front, obs.back,
                                     obs.same, obs.holes, clear(), 1., lattice, 21, counts);
        if (!u)
            throw PcbEscapeError(
                ref +
                ": no feasible redundancy-partner seat (judgment:2 — a lone stitch via is a SPOF)");
        Via v;
        v.u = *u;
        v.v = base.v;
        v.dia = base.dia;
        v.drill = base.drill;
        v.role = "redundant";
        vias.push_back(v);
        obs.holes.emplace_back(v.u, v.v, v.drill / 2, "escape-via " + ref);
        SeatLedger l;
        l.kind = "redundant_via";
        l.conn = ref;
        l.u = v.u;
        l.v = v.v;
        meta.ledger.push_back(l);
    }
    std::map<std::string, std::vector<EscapeLadderSeg>> ladders;
    for (const auto &[ref, vias] : by_conn) {
        const auto &c = conns.at(ref);
        const auto &inst = m.insts[c.index];
        std::vector<std::pair<double, double>> uv;
        for (const auto &v : vias)
            uv.emplace_back(v.u, v.v);
        std::vector<EscapeLadderSeg> segs;
        const auto grounds = ground_pads(inst, c, counts);
        if (grounds.empty())
            throw PcbEscapeError(ref + ": no GND attach options on the connector");
        const double pad_width = 2 * c.contacts.half_w;
        const double native_gap = c.contacts.pitch - pad_width;
        if (!m.land_spacing) throw PcbEscapeError(ref + ": the board model carries no land-spacing policy for the GND ladder");
        const auto &land = *m.land_spacing;
        if (native_gap < land.fab_minimum)
            throw PcbEscapeError(ref + ": the land pattern's own pad gap " + f(native_gap, 4) +
                                 " mm is below the fabricator's minimum spacing " + f(land.fab_minimum, 4) + " mm");
        try {
            segs = escape_ladder_plan(grounds, uv, c.contacts.pitch, .001, c.contacts.row_v, pad_width,
                                      pad_width, .30, counts);
        } catch (const std::runtime_error &e) {
            throw PcbEscapeError(ref + ": " + e.what());
        }
        std::vector<LadderStubObstacle> nearby;
        for (const auto &[x0, y0, x1, y1, rule, label] : obstacles.at(ref).front) {
            const bool same = label.rfind(inst.ref + "(", 0) == 0;
            const auto pad = label.substr(label.rfind('.') + 1);
            const auto net = inst.pad_nets.find(pad);
            nearby.push_back({x0, y0, x1, y1, rule, label, same && net != inst.pad_nets.end() ? net->second.second : std::string{}, same});
        }
        const auto land_requirement = [&](const std::string &net) {
            return copper_pair_requirement(m, true, "GND", net);
        };
        LadderStubEvidence evidence;
        evidence.connector = ref;
        evidence.pad_width = pad_width;
        evidence.native_gap = native_gap;
        evidence.fab_minimum = land.fab_minimum;
        evidence.nearest_same = evidence.nearest_other = evidence.narrowest = std::numeric_limits<double>::infinity();
        std::vector<EscapeLadderSeg> kept;
        for (auto s : segs) {
            s.w = ladder_stub_width(s, pad_width, track_foreign_clearance.value, nearby);
            if (ladder_stub_joins_pad(s)) evidence.narrowest = std::min(evidence.narrowest, s.w);
            if (s.w < land.fab_minimum_track) {
                evidence.dropped.push_back(s.role + " " + point_repr(s.ax, s.ay) + "-" + point_repr(s.bx, s.by) +
                                           ": no width at or above the fabricator's minimum track keeps the net-class clearance");
                continue;
            }
            const auto violation = ladder_stub_violation(s, pad_width, native_gap, track_foreign_clearance.value, nearby, land_requirement, evidence);
            if (!violation) {
                kept.push_back(s);
                ++evidence.kept;
                continue;
            }
            const auto where = s.role + " " + point_repr(s.ax, s.ay) + "-" + point_repr(s.bx, s.by) + ": " + *violation;
            if (!ladder_stub_joins_pad(s)) throw PcbEscapeError(ref + ": ladder " + where);
            evidence.dropped.push_back(where);
        }
        SeatLedger rule_row;
        rule_row.kind = "ladder_stub_rule";
        rule_row.conn = ref;
        rule_row.dia = pad_width;
        rule_row.at = native_gap;
        rule_row.worst = evidence.nearest_same;
        rule_row.depth = static_cast<int>(evidence.dropped.size());
        rule_row.members = {ladder_stub_report(evidence)};
        meta.ledger.push_back(rule_row);
        ladders[ref] = std::move(kept);
    }
    self_check(m, conns, by_conn, ladders, zone, counts);
    for (auto &[ref, vias] : by_conn) {
        const auto &inst = m.insts[conns.at(ref).index];
        std::stable_sort(vias.begin(), vias.end(), [](const auto &a, const auto &b) {
            return std::tie(a.u, a.v) < std::tie(b.u, b.v);
        });
        for (const auto &v : vias) {
            PcbCheckCopper cu;
            cu.kind = "via";
            auto [x, y] = board(inst, v.u, v.v);
            std::tie(cu.x, cu.y) = std::pair{escape_copper_precision4dp(x, counts),
                                          escape_copper_precision4dp(y, counts)};
            cu.size = v.dia;
            cu.drill = v.drill;
            cu.net = gn->second;
            cu.net_name = "GND";
            cu.group = "som_escape";
            cu.conn = ref;
            cu.role = v.role;
            out.copper.push_back(cu);
        }
        meta.vias[ref] = static_cast<int>(vias.size());
    }
    for (auto &[ref, segs] : ladders) {
        const auto &inst = m.insts[conns.at(ref).index];
        std::stable_sort(segs.begin(), segs.end(), [](const auto &a, const auto &b) {
            return std::tie(a.role, a.ax, a.ay, a.bx, a.by) <
                   std::tie(b.role, b.ax, b.ay, b.bx, b.by);
        });
        for (const auto &s : segs) {
            PcbCheckCopper cu;
            cu.kind = "segment";
            cu.layer = inst.side == "bottom" ? "B.Cu" : "F.Cu";
            auto a = board(inst, s.ax, s.ay), b = board(inst, s.bx, s.by);
            std::tie(cu.x1, cu.y1) = std::pair{escape_copper_precision4dp(a.first, counts),
                                            escape_copper_precision4dp(a.second, counts)};
            std::tie(cu.x2, cu.y2) = std::pair{escape_copper_precision4dp(b.first, counts),
                                            escape_copper_precision4dp(b.second, counts)};
            cu.width = s.w;
            cu.net = gn->second;
            cu.net_name = "GND";
            cu.group = "som_escape";
            cu.conn = ref;
            cu.role = s.role;
            out.copper.push_back(cu);
        }
    }
    meta.coexistence = coexistence(input, conns, meta.ledger, sorted);
    for (auto &[ref, per] : meta.coverage_mm)
        for (auto &[pad, d] : per) {
            (void)ref;
            (void)pad;
            meta.worst_cover_mm = std::max(meta.worst_cover_mm, d);
            d = escape_coverage_precision4dp(d, counts);
        }
    meta.worst_cover_mm = escape_coverage_precision4dp(meta.worst_cover_mm, counts);
    meta.escape_region = {escape_region_precision4dp(zone.x0, counts),
                          escape_region_precision4dp(zone.y0, counts),
                          escape_region_precision4dp(zone.x1, counts),
                          escape_region_precision4dp(zone.y1, counts)};
    meta.som_interface_sha256 = pcb_sha256(input.interface_bytes());
    return out;
}
} // namespace schgen
