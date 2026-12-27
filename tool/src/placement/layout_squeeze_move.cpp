#include "layout_squeeze_internal.hpp"

namespace schgen::layout::squeeze_detail {
namespace {

constexpr NamedConstant eject_turn_max_pins{"eject_turn_max_pins", 2, "pins", "policy",
    "maximum fanout pin count of a pushed passive permitted to rotate during recursive ejection"};
[[maybe_unused]] constexpr std::array squeeze_move_registry{eject_turn_max_pins};

bool collect_unique_pushed(const std::vector<std::size_t>& blockers, const std::vector<char>& busy,
                           const std::vector<std::size_t>* unit_of, std::size_t self_part,
                           std::vector<std::size_t>& pushed) {
    pushed.clear();
    pushed.reserve(blockers.size());
    for (const std::size_t blocker : blockers)
        pushed.push_back(unit_of ? (*unit_of)[blocker] : blocker);
    std::sort(pushed.begin(), pushed.end());
    pushed.erase(std::unique(pushed.begin(), pushed.end()), pushed.end());
    if (pushed.size() > static_cast<std::size_t>(constants::eject_width.value)) return false;
    return std::none_of(pushed.begin(), pushed.end(), [&](std::size_t other) {
        return (!unit_of && other == self_part) || busy[other] != 0;
    });
}

std::vector<Point> tap_mate_centres(const Kernel& kernel, std::size_t part, const Tap& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    std::vector<Point> centres;
    for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == part || kernel.parked(pin.part) ||
            problem.parts[pin.part].part_class == PartClass::test_point)
            continue;
        const Pose mate = kernel.placement()[pin.part];
        const Box land = placed(problem.footprints[problem.parts[pin.part].footprint].on(mate.face).pads[pin.pad].copper(),
                                mate.at, mate.turn);
        centres.push_back(Point{(land.x0 + land.x1) / 2 - (land.x0 + land.x1) / 2 % pitch,
                                (land.y0 + land.y1) / 2 - (land.y0 + land.y1) / 2 % pitch});
    }
    return centres;
}

}

bool Squeezer::move_part_from(std::size_t part, Point anchor, const std::vector<Point>& offsets, bool try_turns) {
    if (kernel_.parked(part) || problem_.parts[part].fixed) return false;
    const std::size_t limit = static_cast<std::size_t>(constants::relocate_choices.value);
    const Pose from = kernel_.placement()[part];
    MoveCheckpoint guard(kernel_, {{part, from}}, kernel_.movable_alone(part));
    std::optional<Pose> best;
    Nm best_pulled = 0;
    std::size_t found = 0;
    bool at_before = true;
    const std::size_t turn_limit = try_turns ? static_cast<std::size_t>(turn_count) : std::size_t{1};
    for (std::size_t dt = 0; dt < turn_limit && !best; ++dt) {
        const Turn turn = combined(from.turn, static_cast<Turn>(dt));
        if (dt > 0 && anchor == from.at) {
            Pose turned_pose = from;
            turned_pose.turn = turn;
            if (kernel_.move(part, turned_pose)) {
                at_before = false;
                best = turned_pose;
                best_pulled = kernel_.pulled_length();
                break;
            }
        }
        for (const Point by : offsets) {
            Pose pose = from;
            pose.turn = turn;
            pose.at = shifted(anchor, by);
            if (!kernel_.move(part, pose)) continue;
            at_before = false;
            const Nm pulled = kernel_.pulled_length();
            if (!best || pulled < best_pulled) {
                best = pose;
                best_pulled = pulled;
            }
            if (++found >= limit) break;
            guard.revert();
            at_before = true;
        }
    }
    if (!best) return false;
    if (!at_before && kernel_.placement()[part] == *best) return true;
    if (!at_before) guard.revert();
    return kernel_.move(part, *best);
}

bool Squeezer::move_part_near_owner(std::size_t part, const std::vector<Point>& offsets) {
    if (part >= problem_.ownership.size()) return false;
    const std::optional<std::size_t> owner = problem_.ownership[part].owner;
    if (!owner || *owner == part || kernel_.parked(*owner)) return false;
    const Point raw = kernel_.placement()[*owner].at;
    const Point anchor{raw.x - raw.x % options_.pitch, raw.y - raw.y % options_.pitch};
    return move_part_from(part, anchor, offsets, true);
}

bool Squeezer::move_part(std::size_t part, const std::vector<Point>& offsets, bool try_turns) {
    return move_part_from(part, kernel_.placement()[part].at, offsets, try_turns);
}

bool Squeezer::move_unit_translate(std::size_t unit, const std::vector<Point>& offsets) {
    const std::size_t limit = static_cast<std::size_t>(constants::relocate_choices.value);
    MoveCheckpoint guard(kernel_, unit_poses(unit), unit_reserve_free(unit));
    std::optional<Point> best, current;
    Nm best_pulled = 0;
    std::size_t found = 0;
    bool at_before = true;
    std::vector<Move> moves_buf;
    for (const Point by : offsets) {
        carried_into(unit, by, moves_buf);
        if (!kernel_.move_many(moves_buf)) continue;
        at_before = false;
        current = by;
        const Nm pulled = kernel_.pulled_length();
        if (!best || pulled < best_pulled) {
            best = by;
            best_pulled = pulled;
        }
        if (++found >= limit) break;
        guard.revert();
        at_before = true;
    }
    if (!best) {
        if (!at_before) guard.revert();
        return false;
    }
    if (!at_before && current == best) return true;
    if (!at_before) guard.revert();
    carried_into(unit, *best, moves_buf);
    return kernel_.move_many(moves_buf);
}

bool Squeezer::move_unit_rotate(std::size_t unit, const std::vector<Point>& offsets) {
    if (unit_edge_side(unit) || bundles_.units[unit].size() <= 1) return false;
    std::vector<std::size_t> active;
    active.reserve(bundles_.units[unit].size());
    for (const std::size_t member : bundles_.units[unit])
        if (!kernel_.parked(member)) active.push_back(member);
    if (active.empty()) return false;
    const Box hull = hull_at(problem_, kernel_.placement(), active);
    const Point pivot{(hull.x0 + hull.x1) / 2 / options_.pitch * options_.pitch,
                      (hull.y0 + hull.y1) / 2 / options_.pitch * options_.pitch};
    const Box board_outline = kernel_.board().outline();
    std::vector<Pose> orig_poses(active.size());
    for (std::size_t i = 0; i < active.size(); ++i) orig_poses[i] = kernel_.placement()[active[i]];
    std::vector<Pose> rot_base(active.size());
    std::vector<Move> moves_buf(active.size());
    for (int quarter = 1; quarter < turn_count; ++quarter) {
        const Turn turn = static_cast<Turn>(quarter);
        Box rot_hull{};
        bool has_rot_hull = false;
        const auto add_rot_box = [&](const Box& box) {
            rot_hull = has_rot_hull ? united(rot_hull, box) : box;
            has_rot_hull = true;
        };
        for (std::size_t i = 0; i < active.size(); ++i) {
            const Pose& from = orig_poses[i];
            const Point arm{from.at.x - pivot.x, from.at.y - pivot.y};
            rot_base[i] = {shifted(pivot, turned(arm, turn)), combined(from.turn, turn), from.face};
            const Part& item = problem_.parts[active[i]];
            const Variant& variant = problem_.footprints[item.footprint].on(rot_base[i].face);
            if (variant.pad_hull && problem_.rules.edge_clearance >= 0)
                add_rot_box(placed(*variant.pad_hull, rot_base[i].at, rot_base[i].turn));
            if (!item.edge && problem_.rules.edge_setback > 0)
                add_rot_box(placed(variant.gate_box, rot_base[i].at, rot_base[i].turn));
        }
        const auto try_shift = [&](Point by) -> bool {
            if (has_rot_hull && !inside(shifted(rot_hull, by), board_outline)) return false;
            for (std::size_t i = 0; i < active.size(); ++i)
                moves_buf[i] = {active[i], {shifted(rot_base[i].at, by), rot_base[i].turn, rot_base[i].face}};
            return kernel_.move_many(moves_buf);
        };
        if (try_shift({0, 0})) return true;
        for (const Point by : offsets)
            if (try_shift(by)) return true;
    }
    return false;
}

bool Squeezer::slide_edge_unit(std::size_t unit) {
    const std::optional<Side> side = unit_edge_side(unit);
    if (!side || waiting(unit)) return false;
    std::vector<std::size_t> active;
    for (const std::size_t member : bundles_.units[unit])
        if (!kernel_.parked(member)) active.push_back(member);
    if (active.empty()) return false;
    const Box outline = kernel_.board().outline();
    const Box hull = hull_at(problem_, kernel_.placement(), active);
    const bool horiz = *side == Side::north || *side == Side::south;
    const Nm lo = horiz ? outline.x0 - hull.x0 : outline.y0 - hull.y0;
    const Nm hi = horiz ? outline.x1 - hull.x1 : outline.y1 - hull.y1;
    const Nm step = std::max<Nm>(options_.pitch, static_cast<Nm>(constants::wide_pitch.value));
    std::vector<Point> offsets;
    const Nm max_span = std::max(lo < 0 ? -lo : lo, hi < 0 ? -hi : hi);
    for (Nm dist = step; dist <= max_span; dist += step) {
        if (-dist >= lo && -dist <= hi) offsets.push_back(horiz ? Point{-dist, 0} : Point{0, -dist});
        if (dist >= lo && dist <= hi) offsets.push_back(horiz ? Point{dist, 0} : Point{0, dist});
    }
    return !offsets.empty() && move_unit_translate(unit, offsets);
}

bool Squeezer::move_unit(std::size_t unit, const std::vector<Point>& raw_offsets) {
    if (waiting(unit)) return false;
    const std::vector<Point>& offsets = effective_offsets(unit, raw_offsets);
    if (move_unit_translate(unit, offsets)) return true;
    return move_unit_rotate(unit, offsets);
}

std::optional<std::vector<std::size_t>> Squeezer::push_unit(std::size_t unit, const std::vector<Point>& raw_offsets) {
    if (waiting(unit)) return std::nullopt;
    const std::vector<Point>& offsets = effective_offsets(unit, raw_offsets);
    struct PushUnitCtx {
        const std::vector<std::size_t>* unit_of;
        const std::vector<char>* settled;
    } ctx{&bundles_.unit_of, &settled_};
    const BlockerPolicy policy{&ctx, [](const void* raw, std::size_t blocker) -> bool {
        const auto* c = static_cast<const PushUnitCtx*>(raw);
        return (*c->settled)[(*c->unit_of)[blocker]] == 0;
    }, nullptr, 0};
    std::vector<Move> moves_buf;
    for (const Point by : offsets) {
        carried_into(unit, by, moves_buf);
        const Probe probe = kernel_.probe(moves_buf, &policy);
        if (!probe.placeable) continue;
        if (!kernel_.force(moves_buf)) continue;
        settled_[unit] = 1;
        return probe.blockers;
    }
    return std::nullopt;
}

bool Squeezer::eject(std::size_t unit, std::size_t depth, std::vector<char>& busy,
                     const std::vector<Point>& raw_offsets, std::size_t& budget) {
    const auto& members = bundles_.units[unit];
    if (waiting(unit) ||
        std::any_of(members.begin(), members.end(), [&](std::size_t part) { return problem_.parts[part].fixed; }))
        return false;
    const std::vector<Point>& offsets = effective_offsets(unit, raw_offsets);
    std::size_t branches = 0;
    std::vector<std::size_t> blockers, pushed;
    std::vector<Move> moves_buf;
    struct EjectUnitCtx {
        const std::vector<std::size_t>* unit_of;
        const std::vector<char>* busy;
    } ctx{&bundles_.unit_of, &busy};
    const BlockerPolicy policy{&ctx, [](const void* raw, std::size_t blocker) -> bool {
        const auto* c = static_cast<const EjectUnitCtx*>(raw);
        return (*c->busy)[(*c->unit_of)[blocker]] == 0;
    }, bundles_.unit_of.data(), static_cast<std::size_t>(constants::eject_width.value)};
    for (const Point by : offsets) {
        if (budget == 0) return false;
        --budget;
        carried_into(unit, by, moves_buf);
        if (depth == 0 || branches == static_cast<std::size_t>(constants::eject_branch.value)) {
            if (kernel_.move_many(moves_buf)) return true;
            continue;
        }
        if (!kernel_.move_or_probe(moves_buf, blockers, &policy)) continue;
        if (blockers.empty()) return true;
        if (!collect_unique_pushed(blockers, busy, &bundles_.unit_of, 0, pushed)) continue;
        ++branches;
        const Snapshot before = kernel_.snapshot();
        if (!kernel_.force(moves_buf)) continue;
        busy[unit] = 1;
        bool sound = true;
        for (std::size_t index = 0; sound && index < pushed.size(); ++index)
            sound = eject(pushed[index], depth - 1, busy, raw_offsets, budget);
        busy[unit] = 0;
        for (std::size_t index = 0; sound && index < members.size(); ++index)
            sound = !kernel_.breach(members[index]);
        if (sound) return true;
        kernel_.restore(before);
    }
    return false;
}

std::optional<std::vector<std::size_t>> Squeezer::push_part(std::size_t part, const std::vector<Point>& offsets,
                                                            bool try_turns) {
    if (kernel_.parked(part) || problem_.parts[part].fixed) return std::nullopt;
    const Pose from = kernel_.placement()[part];
    const int turns = (try_turns && !problem_.parts[part].edge) ? turn_count : 1;
    struct PushPartCtx {
        std::size_t self;
        const std::vector<char>* settled_parts;
    } ctx{part, &settled_parts_};
    const BlockerPolicy policy{&ctx, [](const void* raw, std::size_t blocker) -> bool {
        const auto* c = static_cast<const PushPartCtx*>(raw);
        return blocker != c->self && (*c->settled_parts)[blocker] == 0;
    }, nullptr, 0};
    std::vector<Move> moves_buf(1);
    for (int dt = 0; dt < turns; ++dt) {
        const Turn turn = combined(from.turn, static_cast<Turn>(dt));
        for (const Point by : offsets) {
            Pose pose = from;
            pose.turn = turn;
            pose.at = shifted(from.at, by);
            moves_buf[0] = {part, pose};
            const Probe probe = kernel_.probe(moves_buf, &policy);
            if (!probe.placeable) continue;
            if (!kernel_.force(moves_buf)) continue;
            settled_parts_[part] = 1;
            return probe.blockers;
        }
    }
    return std::nullopt;
}

bool Squeezer::eject_part_from(std::size_t part, Point anchor, std::size_t depth, std::vector<char>& busy,
                               const std::vector<Point>& offsets, std::size_t& budget, bool try_turns) {
    if (kernel_.parked(part) || problem_.parts[part].fixed) return false;
    const Pose from = kernel_.placement()[part];
    std::size_t branches = 0;
    std::vector<std::size_t> blockers, pushed;
    std::vector<Move> moves_buf(1);
    struct EjectPartCtx {
        std::size_t self;
        const std::vector<char>* busy;
    } ctx{part, &busy};
    const BlockerPolicy policy{&ctx, [](const void* raw, std::size_t blocker) -> bool {
        const auto* c = static_cast<const EjectPartCtx*>(raw);
        return blocker != c->self && (*c->busy)[blocker] == 0;
    }, nullptr, static_cast<std::size_t>(constants::eject_width.value)};
    const int turns = (try_turns && !problem_.parts[part].edge) ? turn_count : 1;
    for (int dt = 0; dt < turns; ++dt) {
        const Turn turn = combined(from.turn, static_cast<Turn>(dt));
        for (const Point by : offsets) {
            if (budget == 0) return false;
            --budget;
            Pose pose = from;
            pose.turn = turn;
            pose.at = shifted(anchor, by);
            if (depth == 0 || branches == static_cast<std::size_t>(constants::eject_branch.value)) {
                if (kernel_.move(part, pose)) return true;
                continue;
            }
            moves_buf[0] = {part, pose};
            if (!kernel_.move_or_probe(moves_buf, blockers, &policy)) continue;
            if (blockers.empty()) return true;
            if (!collect_unique_pushed(blockers, busy, nullptr, part, pushed)) continue;
            ++branches;
            const Snapshot before = kernel_.snapshot();
            if (!kernel_.force(moves_buf)) continue;
            busy[part] = 1;
            bool sound = true;
            for (std::size_t index = 0; sound && index < pushed.size(); ++index)
                sound = eject_part(
                    pushed[index], depth - 1, busy, offsets, budget,
                    problem_.parts[pushed[index]].fanout_pins <= static_cast<int>(eject_turn_max_pins.value));
            busy[part] = 0;
            sound = sound && !kernel_.breach(part);
            if (sound) return true;
            kernel_.restore(before);
        }
    }
    return false;
}

bool Squeezer::eject_part_near_owner(std::size_t part, const std::vector<Point>& offsets) {
    if (part >= problem_.ownership.size()) return false;
    const std::optional<std::size_t> owner = problem_.ownership[part].owner;
    if (!owner || *owner == part || kernel_.parked(*owner)) return false;
    const Point raw = kernel_.placement()[*owner].at;
    const Point anchor{raw.x - raw.x % options_.pitch, raw.y - raw.y % options_.pitch};
    std::vector<char> busy(problem_.parts.size(), 0);
    busy[*owner] = 1;
    std::size_t budget = static_cast<std::size_t>(constants::eject_budget.value);
    return eject_part_from(part, anchor, static_cast<std::size_t>(constants::eject_depth.value), busy, offsets, budget,
                           true);
}

bool Squeezer::eject_part(std::size_t part, std::size_t depth, std::vector<char>& busy,
                          const std::vector<Point>& offsets, std::size_t& budget, bool try_turns) {
    return eject_part_from(part, kernel_.placement()[part].at, depth, busy, offsets, budget, try_turns);
}

bool Squeezer::reseat_tap(std::size_t part) {
    if (!tap_of_[part]) return false;
    const Tap& rule = problem_.constraints.taps[*tap_of_[part]];
    const Pose from = kernel_.placement()[part];
    const bool was_parked = kernel_.parked(part);
    if (!was_parked && !kernel_.movable_alone(part) && !kernel_.release(part)) return false;
    const Variant& variant = problem_.footprints[problem_.parts[part].footprint].on(from.face);
    const Box pad = variant.pads[rule.pad].copper();
    const Nm reach = rule.limit + kernel_.tap_room(rule) + std::max(pad.width(), pad.height());
    const std::vector<Point> centres = tap_mate_centres(kernel_, part, rule, options_.pitch);
    if (centres.empty()) return false;
    std::vector<Face> faces{from.face};
    if (problem_.footprints[problem_.parts[part].footprint].flippable && !problem_.parts[part].top_only)
        faces.push_back(from.face == Face::top ? Face::bottom : Face::top);
    const std::vector<Point> near_ring = seat_ring(options_.pitch, reach, {0, 0});
    for (const Point centre : centres)
        for (const Point by : near_ring) {
            const Point at = shifted(centre, by);
            for (const Face face : faces) {
                const Pose pose{at, from.turn, face};
                if (face == Face::bottom && kernel_.crowds_escape(part, pose)) continue;
                if (was_parked ? kernel_.seat(part, pose) : kernel_.move(part, pose)) return true;
            }
        }
    return false;
}

std::string Squeezer::pinned(std::size_t part, const std::vector<Point>& offsets) {
    const std::size_t unit = bundles_.unit_of[part];
    std::map<std::string, std::size_t> tally;
    std::vector<Move> moves_buf;
    for (const Point by : offsets) {
        carried_into(unit, by, moves_buf);
        const Probe probe = kernel_.probe(moves_buf);
        if (probe.placeable) {
            ++tally[probe.blockers.empty() ? "free"
                                         : "free once " + problem_.parts[probe.blockers.front()].reference + " moves"];
            continue;
        }
        const Snapshot before = kernel_.snapshot();
        std::string reason = "a reserved field cannot follow";
        if (kernel_.force(moves_buf)) {
            reason = "the cluster as a whole";
            for (const Move& move : moves_buf)
                if (const auto found = kernel_.breach(move.part)) {
                    const std::size_t other = found->part == move.part ? found->other : found->part;
                    reason = std::string(breach_name(found->kind)) + " against " +
                             (other != move.part && other < problem_.parts.size() ? problem_.parts[other].reference
                                                                                  : std::string("the board"));
                    break;
                }
        }
        kernel_.restore(before);
        ++tally[reason];
    }
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [reason, count] : tally) ranked.emplace_back(count, reason);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::string text = "; of " + std::to_string(offsets.size()) + " nearby positions for " +
                       problem_.parts[part].reference + " (cluster of " +
                       std::to_string(bundles_.units[unit].size()) + ")";
    const std::size_t rows = static_cast<std::size_t>(constants::pinned_rows.value);
    for (std::size_t index = 0; index < ranked.size() && index < rows; ++index)
        text += ", " + std::to_string(ranked[index].first) + " " + ranked[index].second;
    return text;
}

std::string Squeezer::named(const Violation& violation) const {
    return problem_.parts[violation.part].reference + " " + breach_name(violation.kind) + " " +
           problem_.parts[violation.other].reference;
}

}
