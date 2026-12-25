#include "pcb_placement_internal.hpp"
#include "schgen/board_decision_policy.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/legalize.hpp"
#include "schgen/pcb_escape.hpp"
#include "schgen/precision_ops.hpp"

namespace schgen::pcb_placement {
using quantization_policy::kPageOriginMm;
void Placer::breathe(const std::string &phase) {
    using board_decision_policy::breathe_epsilon_mm;
    using board_decision_policy::breathe_step_mm;
    static const std::string delta_label="breathe_delta_precision",commit_label="breathe_commit_precision",
        forward_label="breathe_forward_steps",retreat_label="breathe_retreat_steps";
    const auto delta_precision=[&](double value){
        checked_quantization_add(ctx.quantization,delta_label);return breathe_delta_precision(value);
    };
    const auto commit_precision=[&](double value){
        checked_quantization_add(ctx.quantization,commit_label);return breathe_commit_precision(value);
    };
    const auto forward_steps=[&](double distance){
        checked_quantization_add(ctx.quantization,forward_label);return breathe_forward_steps(distance,breathe_step_mm);
    };
    const auto retreat_steps=[&](double distance){
        checked_quantization_add(ctx.quantization,retreat_label);return breathe_retreat_steps(distance,breathe_step_mm);
    };
    double pc = ctx.clearance;
    const bool compact = ctx.in.floorplan.compact_search;
    std::map<std::string, std::string> declared_owner;
    if (compact)
        for (const auto &[sheet, evidence] : ctx.in.owned_groups) {
            if (!evidence)
                throw std::runtime_error("breathe: null trusted ownership for " + sheet);
            for (const auto &row : owned_group_placements(*evidence)) {
                if (!pos.count(row.owner) && !pos.count(row.cap))
                    continue;
                if (!pos.count(row.owner) || !pos.count(row.cap) ||
                    ctx.by_ref.at(row.owner).sheet != sheet || ctx.by_ref.at(row.cap).sheet != sheet ||
                    row.owner == row.cap || !declared_owner.emplace(row.cap, row.owner).second)
                    throw std::runtime_error("breathe: incomplete or inconsistent owned group in " + sheet);
            }
        }
    std::vector<std::string> movable, fixed_parts;
    std::set<std::string> contracted;
    for (const auto &[sheet, p] : origins) {
        (void)p;
        if (ctx.wired.count(sheet) && ctx.in.contracts.count(sheet))
            contracted.insert(sheet);
    }
    for (const auto &[r, p] : pos) {
        (void)p;
        if (!geometry.bbox_of.count(r) || !geometry.resolvable.count(r)) {
            fixed_parts.push_back(r);
            continue;
        }
        const auto &b = ctx.by_ref.at(r);
        bool immovable = module_connector_sheet(ctx.in.floorplan.roles, b.sheet) ||
                         std::find(geometry.mh_refs.begin(), geometry.mh_refs.end(), r) !=
                             geometry.mh_refs.end() ||
                         geometry.conn_edge.count(r) || under_module_sheet(ctx.in.floorplan.roles, b.sheet) ||
                         b.footprint.find("Fiducial") != std::string::npos ||
                         contracted.count(b.sheet) || contract_members.count(r) ||
                         // Context stores wired/near-target SHEET names. Keep
                         // the frozen default path; compact ownership-aware
                         // breathing must not move an exempt sheet indirectly.
                         ctx.l4_exempt.count(compact ? b.sheet : r);
        (immovable ? fixed_parts : movable).push_back(r);
    }
    if (compact && !declared_owner.empty()) {
        std::set<std::string> locked(fixed_parts.begin(), fixed_parts.end());
        // A relationship grants no extra movement permission. If either end
        // is fixed, freeze its connected group rather than moving it indirectly
        // or detaching its capacitor and assigning it to a nearer subject.
        for (const auto &[cap, owner] : declared_owner) {
            (void)cap;
            if (!locked.count(owner) && pins(owner) < 3) locked.insert(owner);
        }
        bool changed;
        do {
            changed = false;
            for (const auto &[cap, owner] : declared_owner)
                if (locked.count(cap) || locked.count(owner)) {
                    changed |= locked.insert(cap).second;
                    changed |= locked.insert(owner).second;
                }
        } while (changed);
        movable.erase(std::remove_if(movable.begin(), movable.end(), [&](const auto &r) {
            if (!locked.count(r)) return false;
            fixed_parts.push_back(r);
            return true;
        }), movable.end());
    }
    if (movable.empty())
        return;
    // Trial search must not clear a fixed reservation or another component's
    // raster halo when temporarily removing the group being considered.
    // Retain the accepted default layout until this path has full-board proof.
    const auto grid_mode = ctx.in.floorplan.compact_search
        ? BreatheGrid::Mode::Counted : BreatheGrid::Mode::Assignment;
    BreatheGrid top(width, height, .25, kPageOriginMm, kPageOriginMm, &ctx.quantization, grid_mode),
        bottom(width, height, .25, kPageOriginMm, kPageOriginMm, &ctx.quantization, grid_mode);
    auto grid = [&](const std::string &r) -> BreatheGrid & {
        return side(r) == "bottom" ? bottom : top;
    };
    auto opposite_grid = [&](const std::string &r) -> BreatheGrid & {
        return side(r) == "bottom" ? top : bottom;
    };
    std::set<std::string> through;
    for (const auto &[r, p] : pos) {
        (void)p;
        if (geometry.resolvable.count(r) && geometry.bbox_of.count(r) &&
            has_thru_pads_from_text(mod(r)->bytes))
            through.insert(r);
    }
    // The own-face movable halo remains pc/2; a through-hole reservation
    // remains the full pc on the opposite face, at the same physical pose.
    auto stamp_movable = [&](const std::string &r, int value) {
        const auto b = box(r, pos.at(r));
        grid(r).stamp(grow_rect(b, pc / 2), value, &ctx.quantization);
        if (compact && through.count(r))
            opposite_grid(r).stamp(grow_rect(b, pc), value, &ctx.quantization);
    };
    auto page_keepout = offset_rect(keepout, kPageOriginMm, kPageOriginMm);
    const bool daughter = ctx.in.floorplan.project.daughter_mode;
    for (auto *g : {&top, &bottom}) {
        g->stamp({kPageOriginMm, kPageOriginMm, kPageOriginMm + width, kPageOriginMm + .6}, 1, &ctx.quantization);
        g->stamp({kPageOriginMm, kPageOriginMm + height - .6, kPageOriginMm + width, kPageOriginMm + height}, 1, &ctx.quantization);
        g->stamp({kPageOriginMm, kPageOriginMm, kPageOriginMm + .6, kPageOriginMm + height}, 1, &ctx.quantization);
        g->stamp({kPageOriginMm + width - .6, kPageOriginMm, kPageOriginMm + width, kPageOriginMm + height}, 1, &ctx.quantization);
        if (!daughter) {
            g->stamp(page_keepout, 1, &ctx.quantization);
            g->stamp(grow_rect(page_keepout, 2), 1, &ctx.quantization);
        }
        if (!daughter || g == &bottom) {
            for (const auto &[r, j] : som_refs) {
                (void)j;
                if (geometry.bbox_of.count(r) && pos.count(r))
                    g->stamp(grow_rect(box(r, pos.at(r)), 6), 1, &ctx.quantization);
            }
        }
    }
    if (daughter) {
        for (const auto &fp : {FloorplanPoint{kPageOriginMm + 4.5, kPageOriginMm + 4.5},
                               FloorplanPoint{kPageOriginMm + width - 4.5, kPageOriginMm + height - 4.5},
                               FloorplanPoint{kPageOriginMm + 4.5, kPageOriginMm + height - 4.5}})
            top.stamp({fp.first - 1.2, fp.second - 1.2, fp.first + 1.2, fp.second + 1.2}, 1, &ctx.quantization);
        const auto v1 = check_return_path(ctx.in.som_interface, ctx.in.return_path_footprints);
        std::map<std::string, std::vector<std::string>> failing_pads;
        for (const auto &v : v1.violations) failing_pads[v.ref].push_back(v.pad);
        const double span = layout::constants::daughter_stitch_half_width.value;
        for (const auto &[r, j] : som_refs) {
            if (!pos.count(r) || !geometry.resolvable.count(r)) continue;
            const auto fit = failing_pads.find(j);
            if (fit == failing_pads.end()) continue;
            const auto fp = mod(r);
            if (!fp) continue;
            const Box4 local_cor = pcb_escape_corridor_local(*fp);
            const auto &at = pos.at(r);
            const double rrot = rot(r);
            for (const auto &pad_name : fit->second) {
                for (const auto &[pname, ptype, px, py, prot, pw, ph] : fp->pads) {
                    (void)ptype; (void)py; (void)prot; (void)pw; (void)ph;
                    if (pname != pad_name) continue;
                    const Box4 local_win{std::max(local_cor.x0, px - span), local_cor.y0,
                                         std::min(local_cor.x1, px + span), local_cor.y1};
                    const Box4 b = corridor_board_rect(local_win, at.first, at.second, rrot, &ctx.quantization);
                    top.stamp(offset_rect(b, kPageOriginMm, kPageOriginMm), 1, &ctx.quantization);
                    break;
                }
            }
        }
    }
    for (const auto &r : fixed_parts)
        if (geometry.bbox_of.count(r) && geometry.resolvable.count(r))
            grid(r).stamp(grow_rect(box(r, pos.at(r)), pc), 1, &ctx.quantization);
    for (const auto &[r, p] : pos)
        if (compact) {
            if (through.count(r))
                opposite_grid(r).stamp(grow_rect(box(r, p), pc), 1, &ctx.quantization);
        } else if (side(r) == "top" && geometry.resolvable.count(r) && geometry.bbox_of.count(r) &&
                   has_thru_pads_from_text(mod(r)->bytes))
            bottom.stamp(grow_rect(box(r, p), pc), 1, &ctx.quantization);
    std::map<std::string, std::vector<std::string>> by_sheet;
    for (const auto &r : movable) {
        grid(r).stamp(grow_rect(box(r, pos.at(r)), pc / 2), 1, &ctx.quantization);
        by_sheet[ctx.by_ref.at(r).sheet].push_back(r);
    }
    auto cp = [&](const std::string &r) {
        return is_cluster_passive(r, pins(r), {"RS", "RJ", "RN", "LED"}, {"R", "C", "L"});
    };
    struct Group {
        std::string anchor, sheet;
        std::set<std::string> members;
        double need = 0, target = 0, deficit = 0;
    };
    std::vector<Group> groups;
    for (const auto &[sheet, refs] : by_sheet) {
        std::vector<std::string> subjects;
        for (const auto &r : refs)
            if (pins(r) >= 3 && !declared_owner.count(r))
                subjects.push_back(r);
        if (subjects.empty())
            continue;
        std::map<std::string, std::set<std::string>> assigned;
        for (const auto &r : refs)
            if (pins(r) < 3 || declared_owner.count(r)) {
                if (const auto owner = declared_owner.find(r); owner != declared_owner.end()) {
                    if (std::find(subjects.begin(), subjects.end(), owner->second) == subjects.end())
                        throw std::runtime_error("breathe: owned member lacks an eligible anchor: " + r);
                    assigned[owner->second].insert(r);
                    continue;
                }
                auto best = *std::min_element(
                    subjects.begin(), subjects.end(), [&](const auto &a, const auto &b) {
                        auto p = pos.at(r), pa = pos.at(a), pb = pos.at(b);
                        return std::make_pair(std::hypot(pa.first - p.first, pa.second - p.second),
                                              a) <
                               std::make_pair(std::hypot(pb.first - p.first, pb.second - p.second),
                                              b);
                    });
                assigned[best].insert(r);
            }
        for (const auto &r : subjects) {
            assigned[r].insert(r);
            groups.push_back({r, sheet, assigned[r], need(pins(r)), need(pins(r)) + 1, 0});
        }
    }
    Offsets seed;
    for (const auto &r : movable)
        seed[r] = pos.at(r);
    std::map<std::string, FloorplanPoint> centroid;
    std::map<std::string, double> diag, area, disp;
    for (const auto &[sheet, refs] : by_sheet) {
        std::vector<FloorplanPoint> points;
        std::vector<Box4> boxes;
        double total = 0;
        for (const auto &r : refs) {
            points.push_back(pos.at(r));
            boxes.push_back(box(r, pos.at(r)));
            auto b = box(r, {0, 0});
            total += (b.x1 - b.x0) * (b.y1 - b.y0);
        }
        centroid[sheet] = points_centroid(points);
        auto b = *boxes_union(boxes);
        diag[sheet] = .5 * std::hypot(b.x1 - b.x0, b.y1 - b.y0);
        area[sheet] = total ? total : 1;
        disp[sheet] = (b.x1 - b.x0) * (b.y1 - b.y0) / area[sheet];
    }
    auto leash = [&](const Group &g, FloorplanPoint delta, const Offsets *rounded = nullptr) {
        const auto &refs = by_sheet.at(g.sheet);
        std::vector<FloorplanPoint> points;
        for (const auto &r : refs) {
            auto p = pos.at(r);
            if (rounded && g.members.count(r)) {
                p = rounded->at(r);
            } else if (g.members.count(r)) {
                p.first += delta.first;
                p.second += delta.second;
            }
            points.push_back(p);
        }
        auto c = points_centroid(points), s = centroid.at(g.sheet);
        double radius =
            phase == "A"
                ? std::min(11., std::max(2., .5 * diag.at(g.sheet)))
                : std::min(40., std::max(11., std::sqrt(8 * area.at(g.sheet) / 3.141592653589793) -
                                                  diag.at(g.sheet)));
        return std::hypot(c.first - s.first, c.second - s.second) <= radius + breathe_epsilon_mm;
    };
    auto foreign = [&](const std::string &anchor, const std::set<std::string> &members) {
        std::vector<Box4> out;
        auto sheet = ctx.by_ref.at(anchor).sheet;
        for (const auto &[r, p] : pos) {
            if (members.count(r) || !geometry.bbox_of.count(r) || !geometry.resolvable.count(r) ||
                side(r) != side(anchor) || som_refs.count(r))
                continue;
            const auto &part = ctx.by_ref.at(r);
            if (pcb_is_df40_part(sheet_role(ctx.in.floorplan.roles, part.sheet).module_connector,pins(r)) || part.footprint.find("Fiducial") != std::string::npos ||
                is_testpoint_ref(r) || (part.sheet == sheet && cp(r)))
                continue;
            out.push_back(box(r, p));
        }
        return out;
    };
    auto clearance = [](Box4 b, const std::vector<Box4> &boxes) {
        double best = std::numeric_limits<double>::infinity();
        for (const auto &f : boxes)
            best = std::min(best, rect_gap(b, f));
        return best;
    };
    for (auto &g : groups)
        g.deficit =
            g.target - clearance(box(g.anchor, pos.at(g.anchor)), foreign(g.anchor, g.members));
    std::stable_sort(groups.begin(), groups.end(), [](const auto &a, const auto &b) {
        return std::make_pair(-a.deficit, a.anchor) < std::make_pair(-b.deficit, b.anchor);
    });
    std::vector<std::string> guards;
    for (const auto &[r, p] : pos) {
        (void)p;
        if (!geometry.bbox_of.count(r) || !geometry.resolvable.count(r) || som_refs.count(r))
            continue;
        int n = pins(r);
        if (n >= 3 && !pcb_is_df40_part(sheet_role(ctx.in.floorplan.roles, ctx.by_ref.at(r).sheet).module_connector,n) && need(n) > pc + 1e-9)
            guards.push_back(r);
    }
    auto free = [&](const Group &g, FloorplanPoint delta, const Offsets *rounded = nullptr) {
        for (const auto &r : g.members) {
            auto old = pos.at(r);
            auto b = box(r, rounded ? rounded->at(r) :
                         FloorplanPoint{old.first + delta.first, old.second + delta.second});
            if (!grid(r).free(grow_rect(b, pc / 2), &ctx.quantization))
                return false;
            if (compact && through.count(r) &&
                !opposite_grid(r).free(grow_rect(b, pc), &ctx.quantization))
                return false;
            for (const auto &s : guards) {
                if (g.members.count(s) || side(r) != side(s))
                    continue;
                if ((cp(r) && ctx.by_ref.at(r).sheet == ctx.by_ref.at(s).sheet) ||
                    is_testpoint_ref(r))
                    continue;
                if (rect_gap(b, box(s, pos.at(s))) < need(pins(s)) - breathe_epsilon_mm)
                    return false;
            }
            if (pins(r) >= 3 && need(pins(r)) > pc + 1e-9) {
                auto fb = foreign(r, g.members);
                double old_clear = clearance(box(r, old), fb), new_clear = clearance(b, fb);
                if (new_clear < std::min(need(pins(r)), old_clear) - breathe_epsilon_mm)
                    return false;
            }
            if (rounded) {
                // Per-member rounding is not a rigid translation. The grid
                // deliberately omits this group while testing it, so check
                // internal separation too, including mixed-face THT members.
                const auto margin = [](Box4 a, Box4 other) {
                    return std::max({a.x0-other.x1, other.x0-a.x1,
                                     a.y0-other.y1, other.y0-a.y1});
                };
                for (const auto &s : g.members) {
                    if (s >= r || (side(r) != side(s) &&
                                   !through.count(r) && !through.count(s)))
                        continue;
                    const double before = margin(box(r, old), box(s, pos.at(s)));
                    if (margin(b, box(s, rounded->at(s))) < std::min(pc, before))
                        return false;
                }
            }
        }
        return true;
    };
    auto snap = [&](const Group &g, FloorplanPoint delta) {
        auto p = pos.at(g.anchor);
        return FloorplanPoint{
            delta_precision(ctx.fixed_grid(kPageOriginMm + p.first + delta.first, "breathe_anchor_grid") - kPageOriginMm - p.first),
            delta_precision(ctx.fixed_grid(kPageOriginMm + p.second + delta.second, "breathe_anchor_grid") - kPageOriginMm - p.second)};
    };
    // A raster is a search accelerator, not the physical clearance oracle.
    // In assignment mode removing one group can erase a shared obstacle cell;
    // independent coordinate rounding can also break a rigid group. Validate
    // the whole proposed commit against exact boxes on both physical faces.
    // Existing undersized gaps are not made worse by this optimisation pass.
    const auto preserves_clearance = [&](const Offsets &candidate) {
        const auto margin = [](Box4 a, Box4 b) {
            return std::max({a.x0-b.x1, b.x0-a.x1, a.y0-b.y1, b.y0-a.y1});
        };
        for (const auto &[r, next] : candidate) {
            if (!geometry.bbox_of.count(r) || !geometry.resolvable.count(r)) continue;
            const auto before = box(r, pos.at(r)), after = box(r, next);
            for (const auto &[s, old] : pos) {
                if (s == r || (candidate.count(s) && s < r) ||
                    !geometry.bbox_of.count(s) || !geometry.resolvable.count(s) ||
                    (side(r) != side(s) && !through.count(r) && !through.count(s))) continue;
                const auto other = candidate.find(s);
                if (margin(after, box(s, other == candidate.end() ? old : other->second)) <
                    std::min(pc, margin(before, box(s, old)))) return false;
            }
        }
        return true;
    };
    for (const auto &g : groups) {
        auto fb = foreign(g.anchor, g.members);
        auto mb = box(g.anchor, pos.at(g.anchor));
        double cur = clearance(mb, fb);
        if (cur >= g.target - breathe_epsilon_mm)
            continue;
        double reach = g.target - cur + 2;
        std::vector<FloorplanPoint> directions;
        if (!fb.empty()) {
            auto closest = *std::min_element(fb.begin(), fb.end(), [&](Box4 a, Box4 b) {
                return rect_gap(mb, a) < rect_gap(mb, b);
            });
            auto mc = rect_center(mb), fc = rect_center(closest);
            double x = mc.first - fc.first, y = mc.second - fc.second, n = std::hypot(x, y);
            if (n > 1e-6)
                directions.push_back({x / n, y / n});
        }
        if (phase != "A") {
            double r2 = std::sqrt(.5);
            for (auto d : std::vector<FloorplanPoint>{
                     {0, -1}, {0, 1}, {1, 0}, {-1, 0}, {r2, -r2}, {-r2, -r2}, {r2, r2}, {-r2, r2}})
                directions.push_back(d);
        }
        for (const auto &r : g.members)
            stamp_movable(r, 0);
        FloorplanPoint best{0, 0};
        double best_clear = cur;
        bool won = false;
        for (auto d : directions) {
            for (int k = 1; k <= forward_steps(reach); ++k) {
                FloorplanPoint delta{d.first * k * breathe_step_mm, d.second * k * breathe_step_mm};
                if (!leash(g, delta) || !free(g, delta))
                    break;
                auto p = pos.at(g.anchor);
                double trial =
                    clearance(box(g.anchor, {p.first + delta.first, p.second + delta.second}), fb);
                if (trial > best_clear + breathe_epsilon_mm) {
                    best_clear = trial;
                    best = delta;
                }
                if (trial >= g.target - breathe_epsilon_mm) {
                    best = delta;
                    won = true;
                    break;
                }
            }
            if (won)
                break;
        }
        if (best != FloorplanPoint{0, 0}) {
            auto snapped = snap(g, best);
            std::optional<FloorplanPoint> commit;
            if (free(g, snapped) && leash(g, snapped))
                commit = snapped;
            else {
                double n = std::hypot(best.first, best.second);
                if (n > 1e-6)
                    for (int k = retreat_steps(n); k > 0; --k) {
                        FloorplanPoint d{best.first / n * k * breathe_step_mm, best.second / n * k * breathe_step_mm};
                        d = snap(g, d);
                        if (free(g, d) && leash(g, d)) {
                            commit = d;
                            break;
                        }
                    }
            }
            if (commit && *commit != FloorplanPoint{0, 0}) {
                Offsets rounded;
                for (const auto &r : g.members) {
                    auto p = pos.at(r);
                    const FloorplanPoint next{commit_precision(p.first + commit->first),
                                              commit_precision(p.second + commit->second)};
                    rounded.emplace(r, next);
                }
                // Keep the incumbent if the final rounded geometry is unsafe;
                // all trial/rounding receipts above still describe actual work.
                const bool shadowed = std::any_of(rounded.begin(), rounded.end(), [&](const auto &entry) {
                    return field_clash(entry.first, entry.second, rounded);
                });
                if ((!compact || (free(g, {0, 0}, &rounded) && leash(g, {0, 0}, &rounded))) &&
                    preserves_clearance(rounded) && !shadowed)
                    for (const auto &[r, p] : rounded)
                        pos[r] = p;
            }
        }
        for (const auto &r : g.members)
            stamp_movable(r, 1);
    }
    for (const auto &[sheet, refs] : by_sheet) {
        if (refs.size() <= 3)
            continue;
        std::vector<Box4> boxes;
        for (const auto &r : refs)
            boxes.push_back(box(r, pos.at(r)));
        auto b = *boxes_union(boxes);
        double d = (b.x1 - b.x0) * (b.y1 - b.y0) / area.at(sheet);
        if (d > std::max(8., disp.at(sheet)) + breathe_epsilon_mm) {
            // Other sheets may now occupy a moved part's vacated halo.
            // Reject the complete pass in both modes: a partial rollback
            // would invalidate already accepted physical-clearance checks.
            // Local grids are discarded; actual-work receipts remain.
            for (const auto &[r, p] : seed)
                pos[r] = p;
            return;
        }
    }
}
} // namespace schgen::pcb_placement
