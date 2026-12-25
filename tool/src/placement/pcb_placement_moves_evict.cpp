#include "pcb_placement_moves_internal.hpp"

namespace schgen::pcb_placement::moves_detail {
namespace {

void emit_evict_event(Placer& p, const std::string& s) {
    p.out.fallback_events.push_back(s);
    p.out.placement_accounting.fallback_events.push_back(s);
}

std::vector<Box4> collect_evict_corridors(const Placer& p, bool daughter) {
    std::vector<Box4> corridors;
    if (!daughter) {
        for (const auto& [r, j] : p.som_refs) {
            (void)j;
            if (p.pos.count(r) && p.geometry.resolvable.count(r))
                corridors.push_back(emitted_escape_corridor(p, r));
        }
        return corridors;
    }
    const auto init_geom = refit_fanout_geometry(p, nullptr);
    const auto init_idx = evict_index(init_geom);
    const auto v1 = check_return_path(p.ctx.in.som_interface, p.ctx.in.return_path_footprints);
    std::map<std::string, std::vector<std::string>> failing_pads;
    for (const auto& v : v1.violations) failing_pads[v.ref].push_back(v.pad);
    for (const auto& [r, j] : p.som_refs) {
        if (!p.pos.count(r) || !p.geometry.resolvable.count(r)) continue;
        corridors.push_back(daughter_stitch_channel(p, r));
        const auto fit = failing_pads.find(j);
        const auto iit = init_idx.find(r);
        if (fit == failing_pads.end() || iit == init_idx.end()) continue;
        const Box4 full = emitted_escape_corridor(p, r);
        const bool horiz = (full.x1 - full.x0) >= (full.y1 - full.y0);
        const double span = layout::constants::daughter_stitch_half_width.value;
        const auto& pboxes = init_geom.geometry_at(iit->second).pad_boxes;
        for (const auto& pad : fit->second) {
            const auto pit = pboxes.find(pad);
            if (pit == pboxes.end()) continue;
            const double cx = (pit->second.x0 + pit->second.x1) * 0.5 - kPageOriginMm;
            const double cy = (pit->second.y0 + pit->second.y1) * 0.5 - kPageOriginMm;
            if (horiz)
                corridors.push_back({std::max(full.x0, cx - span), full.y0, std::min(full.x1, cx + span), full.y1});
            else
                corridors.push_back({full.x0, std::max(full.y0, cy - span), full.x1, std::min(full.y1, cy + span)});
        }
    }
    return corridors;
}

std::vector<std::tuple<double, double, double>> corridor_exits_for(
    Box4 b, const std::vector<Box4>& corridors, double margin) {
    std::vector<std::tuple<double, double, double>> exits;
    for (const auto& c : corridors) {
        if (rects_intersect_open(b, c)) {
            exits.emplace_back(c.x1 - b.x0 + margin, c.x1 - b.x0 + margin, 0);
            exits.emplace_back(b.x1 - c.x0 + margin, -(b.x1 - c.x0 + margin), 0);
            exits.emplace_back(c.y1 - b.y0 + margin, 0, c.y1 - b.y0 + margin);
            exits.emplace_back(b.y1 - c.y0 + margin, 0, -(b.y1 - c.y0 + margin));
        }
    }
    std::sort(exits.begin(), exits.end());
    return exits;
}

std::set<std::string> owned_closure_group(const std::string& ref, const EvictRows& rows) {
    std::set<std::string> group{ref};
    bool added = false;
    do {
        added = false;
        for (const auto& row : rows)
            if (group.count(row.owner) || group.count(row.cap)) {
                added |= group.insert(row.owner).second;
                added |= group.insert(row.cap).second;
            }
    } while (added);
    return group;
}

void apply_trial_poses(Placer& p, const PcbStageRefitPoses& trial) {
    for (const auto& [r, pose] : trial) {
        const FloorplanPoint next{std::get<0>(pose), std::get<1>(pose)};
        const double next_rot = std::get<2>(pose);
        if (p.pos.at(r) != next || p.rot(r) != next_rot) emit_evict_event(p, "corridor_evict_moved");
        p.pos[r] = next;
        if (next_rot == 0) p.rotations.erase(r);
        else p.rotations[r] = next_rot;
    }
}

bool try_corridor_exit_modes(
    Placer& p, const PcbCheckInput& before, const EvictRows& rows,
    const std::vector<Box4>& corridors, const Offsets& entry, const std::string& ref,
    const std::vector<std::tuple<double, double, double>>& exits,
    const std::set<std::string>& group, bool daughter, bool& pass_moved) {
    const std::vector<MovementFrame> frames = daughter
        ? std::vector<MovementFrame>{MovementFrame::CorridorAllocation, MovementFrame::FinalFrameNonregression}
        : std::vector<MovementFrame>{MovementFrame::CorridorAllocation};
    for (const MovementFrame frame : frames) {
        for (int mode = 0; mode < 4; ++mode) {
            if (mode == 1 && group.size() == 1) continue;
            const bool rigid = mode > 0;
            std::set<std::string> base_members = mode == 1 ? group : std::set<std::string>{ref};
            if (mode == 3) {
                base_members.clear();
                const auto& sheet = p.ctx.by_ref.at(ref).sheet;
                for (const auto& [sr, sxy] : entry) {
                    (void)sxy;
                    if (p.ctx.by_ref.count(sr) && p.ctx.by_ref.at(sr).sheet == sheet &&
                        !p.fixed.count(sr) && !p.som_refs.count(sr))
                        base_members.insert(sr);
                }
                if (base_members.size() <= 1) continue;
            }
            if (mode != 2 && !std::all_of(base_members.begin(), base_members.end(),
                                          [&](const auto& r) { return evict_movable(p, r, false, daughter); }))
                continue;
            for (const auto& [distance, ex, ey] : exits) {
                (void)distance;
                for (int k = 0; k < 9; ++k) {
                    const double step_k = daughter ? k * 0.25 : static_cast<double>(k);
                    const double dx = ex + (ex > 0 ? step_k : ex < 0 ? -step_k : 0);
                    const double dy = ey + (ey > 0 ? step_k : ey < 0 ? -step_k : 0);
                    const std::set<std::string> members = mode == 2
                        ? thermal_contact_group(p, before, ref, dx, dy, {}) : base_members;
                    if (mode == 2 && (members.size() <= 1 || !std::all_of(members.begin(), members.end(),
                            [&](const auto& r) { return evict_movable(p, r, false, daughter); })))
                        continue;
                    PcbStageRefitPoses trial;
                    for (const auto& r : members) {
                        const auto old = p.pos.at(r);
                        trial[r] = {placement_evict_trial_precision4dp(old.first + dx, &p.ctx.quantization),
                                    placement_evict_trial_precision4dp(old.second + dy, &p.ctx.quantization),
                                    p.rot(r)};
                    }
                    const auto after = refit_fanout_geometry(p, &trial);
                    if (!evict_legal(p, before, after, members, rows, corridors, rigid, nullptr, frame)) continue;
                    Offsets shifted;
                    for (const auto& [r, pose] : trial) shifted[r] = {std::get<0>(pose), std::get<1>(pose)};
                    if (std::any_of(shifted.begin(), shifted.end(),
                                    [&](const auto& e) { return p.field_clash(e.first, e.second, shifted); }))
                        continue;
                    apply_trial_poses(p, trial);
                    pass_moved = true;
                    return true;
                }
            }
        }
    }
    return false;
}

struct DaughterGroupMember {
    std::string ref;
    FloorplanPoint pos;
    double rot;
    bool tht;
    std::string side;
    Box4 box;
    std::vector<std::tuple<std::string, double, double, double, double, double>> pad_rows;
};

struct DaughterObs {
    Box4 box;
    std::string side;
    bool tht;
    std::vector<double> reqs;
};

struct DaughterGridCand {
    double dist, dx, dy, rot;
};

std::vector<DaughterGroupMember> build_daughter_members(
    const Placer& p, const PcbCheckInput& before, const EvictIndex& index,
    const std::set<std::string>& group) {
    std::vector<DaughterGroupMember> gmembers;
    for (const auto& gr : group) {
        DaughterGroupMember gm{gr, p.pos.at(gr), p.rot(gr), has_thru_pads_from_text(p.mod(gr)->bytes),
                               p.side(gr), evict_box(before, index.at(gr)), {}};
        for (const auto& [pname, ptype, px, py, prot, pw, ph] : p.mod(gr)->pads) {
            (void)pname;
            gm.pad_rows.emplace_back(ptype, px, py, prot, pw, ph);
        }
        gmembers.push_back(std::move(gm));
    }
    return gmembers;
}

std::vector<DaughterObs> build_daughter_obstacles(
    const Placer& p, const PcbCheckInput& before, const EvictIndex& index,
    const std::set<std::string>& group, const std::vector<DaughterGroupMember>& gmembers) {
    std::vector<DaughterObs> obs;
    for (const auto& [sr, si] : index) {
        if (group.count(sr)) continue;
        const auto& other = before.model().insts[si];
        const bool o_tht = has_thru_pads_from_text(other.mod->bytes);
        const Box4 ob = evict_box(before, si);
        std::vector<double> reqs;
        reqs.reserve(gmembers.size());
        for (const auto& gm : gmembers) {
            const double prev_sep = std::max({gm.box.x0 - ob.x1, ob.x0 - gm.box.x1,
                                              gm.box.y0 - ob.y1, ob.y0 - gm.box.y1});
            reqs.push_back(std::min(p.ctx.clearance, prev_sep));
        }
        obs.push_back({ob, other.side, o_tht, std::move(reqs)});
    }
    return obs;
}

std::vector<DaughterGridCand> search_daughter_grid_candidates(
    const Placer& p, const std::vector<DaughterGroupMember>& gmembers,
    const std::vector<DaughterObs>& obs, const std::vector<Box4>& corridors,
    FloorplanPoint old_pos, double cur_rot, bool is_group) {
    std::vector<DaughterGridCand> cands;
    const std::vector<double> rots = is_group
        ? std::vector<double>{cur_rot}
        : std::vector<double>{cur_rot, std::fmod(cur_rot + 90., 360.),
                              std::fmod(cur_rot + 270., 360.), std::fmod(cur_rot + 180., 360.)};
    for (double nrot : rots) {
        std::vector<std::vector<std::tuple<std::string, double, double, double, double>>> local_pads_all;
        local_pads_all.reserve(gmembers.size());
        for (const auto& gm : gmembers)
            local_pads_all.push_back(pad_boxes_local(gm.pad_rows, is_group ? gm.rot : nrot));
        for (double ny = 1.0; ny <= p.height - 1.0 + 1e-6; ny += 0.5) {
            for (double nx = 1.0; nx <= p.width - 1.0 + 1e-6; nx += 0.5) {
                const double dx = nx - old_pos.first, dy = ny - old_pos.second;
                bool ok = true;
                for (std::size_t mi = 0; mi < gmembers.size() && ok; ++mi) {
                    const auto& gm = gmembers[mi];
                    const double mx = gm.pos.first + dx, my = gm.pos.second + dy;
                    const double mrot = is_group ? gm.rot : nrot;
                    const Box4 nb = offset_turned_box(*p.mod(gm.ref)->bbox, mrot, mx, my);
                    if (nb.x0 < 0.6 || nb.y0 < 0.6 || nb.x1 > p.width - 0.6 || nb.y1 > p.height - 0.6) { ok = false; break; }
                    for (const auto& [pt, px0, py0, px1, py1] : local_pads_all[mi]) {
                        (void)pt;
                        if (hit({px0 + mx, py0 + my, px1 + mx, py1 + my}, corridors)) { ok = false; break; }
                    }
                    if (!ok) break;
                    for (const auto& o : obs) {
                        if (gm.side != o.side && !gm.tht && !o.tht) continue;
                        const double sep = std::max({nb.x0 - o.box.x1, o.box.x0 - nb.x1,
                                                     nb.y0 - o.box.y1, o.box.y0 - nb.y1});
                        if (sep < o.reqs[mi]) { ok = false; break; }
                    }
                }
                if (!ok) continue;
                cands.push_back({std::hypot(dx, dy) + (nrot != cur_rot ? 0.25 : 0.0), dx, dy, nrot});
            }
        }
    }
    std::sort(cands.begin(), cands.end(),
              [](const DaughterGridCand& a, const DaughterGridCand& b) { return a.dist < b.dist; });
    return cands;
}

bool try_daughter_grid_evict(Placer& p, const PcbCheckInput& before, const EvictIndex& index,
                             const EvictRows& rows, const std::vector<Box4>& corridors,
                             const std::string& ref, const std::set<std::string>& group,
                             bool& pass_moved) {
    if (!std::all_of(group.begin(), group.end(),
                     [&](const auto& r) { return evict_movable(p, r, false, true) && p.mod(r)->bbox.has_value(); }))
        return false;
    const auto old_pos = p.pos.at(ref);
    const double cur_rot = p.rot(ref);
    const bool is_group = group.size() > 1;
    const auto gmembers = build_daughter_members(p, before, index, group);
    const auto obs = build_daughter_obstacles(p, before, index, group, gmembers);
    const auto cands = search_daughter_grid_candidates(p, gmembers, obs, corridors, old_pos, cur_rot, is_group);
    int legal_tries = 0;
    for (const auto& c : cands) {
        if (++legal_tries > 64) break;
        PcbStageRefitPoses trial;
        Offsets shifted;
        Rotations shifted_rot;
        for (const auto& gm : gmembers) {
            const double mx = placement_evict_trial_precision4dp(gm.pos.first + c.dx, &p.ctx.quantization);
            const double my = placement_evict_trial_precision4dp(gm.pos.second + c.dy, &p.ctx.quantization);
            const double mrot = is_group ? gm.rot : c.rot;
            trial[gm.ref] = {mx, my, mrot};
            shifted[gm.ref] = {mx, my};
            shifted_rot[gm.ref] = mrot;
        }
        const auto after = refit_fanout_geometry(p, &trial);
        if (!evict_legal(p, before, after, group, rows, corridors, is_group, nullptr,
                         MovementFrame::FinalFrameNonregression))
            continue;
        if (std::any_of(shifted.begin(), shifted.end(), [&](const auto& e) {
                return field_clash_at(p.ctx, p.geometry, p.pos, p.rotations, e.first, e.second, shifted, shifted_rot);
            }))
            continue;
        apply_trial_poses(p, trial);
        pass_moved = true;
        return true;
    }
    return false;
}

bool try_legacy_evict_ref(Placer& p, const std::string& ref, Box4& b,
                          const std::vector<Box4>& corridors,
                          const std::vector<Box4>& through,
                          const std::map<std::string, Box4>& bottom,
                          const SubjectMap& subjects) {
    const double pc = p.ctx.clearance;
    const auto exits = corridor_exits_for(b, corridors, pc / 2);
    for (const auto& [d, ex, ey] : exits) {
        (void)d;
        for (int k = 0; k < 9; ++k) {
            double sx = ex + (ex > 0 ? k : ex < 0 ? -k : 0),
                   sy = ey + (ey > 0 ? k : ey < 0 ? -k : 0);
            auto old = p.pos.at(ref);
            FloorplanPoint pt{placement_evict_trial_precision4dp(old.first + sx, &p.ctx.quantization),
                              placement_evict_trial_precision4dp(old.second + sy, &p.ctx.quantization)};
            auto next = p.box(ref, pt);
            if (next.x0 < .6 || next.y0 < .6 || next.x1 > p.width - .6 || next.y1 > p.height - .6 ||
                hit(next, corridors))
                continue;
            auto grown = grow_rect(next, pc);
            bool blocked = hit(grown, through) || p.field_clash(ref, pt);
            for (const auto& [r, other] : bottom)
                if (r != ref && rects_intersect_open(grown, other)) blocked = true;
            for (const auto& [r, s] : subjects)
                if (r != ref && s.first != p.ctx.by_ref.at(ref).sheet &&
                    rects_intersect_open(grown, s.second))
                    blocked = true;
            if (blocked) continue;
            p.pos[ref] = pt;
            b = next;
            return true;
        }
    }
    return false;
}

}

void compact_evict(Placer& p) {
    independently_locked_owned_members(p);
    EvictRows rows;
    for (const auto& [sheet, evidence] : p.ctx.in.owned_groups) {
        (void)sheet;
        for (const auto& row : owned_group_placements(*evidence))
            if (p.pos.count(row.owner)) rows.push_back(row);
    }
    const bool daughter = p.ctx.in.floorplan.project.daughter_mode;
    const std::vector<Box4> corridors = collect_evict_corridors(p, daughter);
    if (corridors.empty()) return;
    const auto entry = p.pos;
    const auto entry_rot = p.rotations;
    try {
        for (int pass = 0; pass < (daughter ? 2 : 1); ++pass) {
            bool pass_moved = false;
            for (const auto& [ref, xy] : entry) {
                (void)xy;
                if (!daughter && !evict_bottom_shadow(p, ref)) continue;
                if (daughter && (p.som_refs.count(ref) || p.fixed.count(ref))) continue;
                const auto before = refit_fanout_geometry(p, nullptr);
                const auto index = evict_index(before);
                if (!index.count(ref))
                    throw PcbZoneInfeasible("compact eviction: unresolved bottom-shadow member " + ref);
                const auto pad_hit = daughter ? daughter_pad_hit_union(before, index.at(ref), corridors)
                                              : std::optional<Box4>{};
                const auto b = pad_hit ? *pad_hit : evict_box(before, index.at(ref));
                if (daughter ? !pad_hit.has_value() : !hit(b, corridors)) continue;
                const auto exits = corridor_exits_for(b, corridors, daughter ? 0.2 : p.ctx.clearance / 2);
                const auto group = owned_closure_group(ref, rows);
                bool moved = try_corridor_exit_modes(p, before, rows, corridors, entry, ref,
                                                     exits, group, daughter, pass_moved);
                if (!moved && daughter)
                    moved = try_daughter_grid_evict(p, before, index, rows, corridors, ref, group, pass_moved);
                if (!moved && !daughter) {
                    emit_evict_event(p, "corridor_stray_unmovable");
                    throw PcbZoneInfeasible("compact eviction: no legal ownership-preserving corridor exit for " + ref);
                }
            }
            if (!pass_moved) break;
        }
        if (!daughter) {
            const auto final = refit_fanout_geometry(p, nullptr);
            for (const auto& [r, i] : evict_index(final))
                if (evict_bottom_shadow(p, r) && hit(evict_box(final, i), corridors)) {
                    emit_evict_event(p, "corridor_stray_unmovable");
                    throw PcbZoneInfeasible("compact eviction: corridor remains obstructed by " + r);
                }
        }
    } catch (...) {
        p.pos = entry;
        p.rotations = entry_rot;
        throw;
    }
}

void legacy_evict(Placer& p) {
    std::vector<Box4> corridors, through;
    std::map<std::string, Box4> bottom;
    SubjectMap subjects;
    double pc = p.ctx.clearance;
    for (const auto& [r, j] : p.som_refs) {
        (void)j;
        if (p.pos.count(r) && p.geometry.resolvable.count(r))
            corridors.push_back(emitted_escape_corridor(p, r));
    }
    for (const auto& [r, at] : p.pos) {
        if (!p.geometry.bbox_of.count(r)) continue;
        if (p.side(r) == "bottom") bottom[r] = p.box(r, at);
        else if (p.geometry.resolvable.count(r) && has_thru_pads_from_text(p.mod(r)->bytes))
            through.push_back(p.box(r, at));
    }
    for (const auto& [r, b] : bottom)
        if (p.geometry.resolvable.count(r) && p.ctx.by_ref.count(r) && p.pins(r) >= 3)
            subjects[r] = {p.ctx.by_ref.at(r).sheet,
                           grow_rect(b, std::max(0., p.ctx.credit(need(p.pins(r))) - pc))};
    for (auto& [ref, b] : bottom) {
        if (!hit(b, corridors)) continue;
        const bool moved = try_legacy_evict_ref(p, ref, b, corridors, through, bottom, subjects);
        p.out.fallback_events.push_back(moved ? "corridor_evict_moved" : "corridor_stray_unmovable");
        p.out.placement_accounting.fallback_events.push_back(p.out.fallback_events.back());
    }
    if (!p.ctx.in.floorplan.project.thermal_copper.empty()) {
        const auto policy = pcb_emit_policy(p.ctx.in.floorplan.project);
        const auto check_fields = plan_preferred_thermal_vias(
            refit_fanout_geometry(p, nullptr, false).model(), policy, nullptr);
        const bool needs_repair = std::any_of(
            check_fields.begin(), check_fields.end(),
            [](const auto& field) { return field.sites.chosen.size() < field.requested; });
        if (needs_repair) compact_recover_thermal(p);
    }
}

}
