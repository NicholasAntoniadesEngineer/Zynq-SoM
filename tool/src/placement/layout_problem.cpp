#include "layout_problem_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace schgen::layout {
namespace {

void validate_parts_and_reserves(const Problem& problem) {
    for (const auto& part : problem.parts) {
        if (part.footprint >= problem.footprints.size())
            throw LayoutError("layout: part " + part.reference + " names no footprint");
        const Footprint& footprint = problem.footprints[part.footprint];
        if (part.pad_nets.size() != footprint.top.pads.size() ||
            part.pad_nets.size() != footprint.bottom.pads.size())
            throw LayoutError("layout: pad count of " + part.reference + " differs between variants");
        for (const int net : part.pad_nets)
            if (net != no_net && (net < 0 || static_cast<std::size_t>(net) >= problem.nets.size()))
                throw LayoutError("layout: part " + part.reference + " names no net");
        if (part.corner && !part.fixed)
            throw LayoutError("layout: corner part " + part.reference + " is not fixed");
    }
    for (const auto& reserve : problem.reserves)
        for (const std::size_t member : reserve.members)
            if (member >= problem.parts.size())
                throw LayoutError("layout: reserved field names an unknown part: " + reserve.source);
}

void validate_footprints_and_pads(const Problem& problem) {
    for (const auto& footprint : problem.footprints)
        if (footprint.top.names != footprint.bottom.names)
            throw LayoutError("layout: pad names of " + footprint.key + " differ between variants");
    for (const auto& footprint : problem.footprints)
        for (const Variant* variant : {&footprint.top, &footprint.bottom})
            for (const auto& pad : variant->pads)
                if (pad.land && (!inside(pad.box, *pad.land) || !variant->pad_hull || !inside(*pad.land, *variant->pad_hull)))
                    throw LayoutError("layout: the drawn land of pad " + pad.name + " of " + footprint.key +
                                      " does not cover its pad or lies outside the pad extent of its footprint");
}

void validate_constraints_and_nets(const Problem& problem) {
    const auto part_known = [&](std::size_t part) { return part < problem.parts.size(); };
    const auto names_known = [&](std::size_t part, const std::vector<std::size_t>& names) {
        const auto& known = problem.footprints[problem.parts[part].footprint].top.names;
        for (const std::size_t name : names)
            if (name >= known.size()) return false;
        return true;
    };
    for (const auto* rules : {&problem.constraints.pad_gaps, &problem.constraints.soft_gaps})
        for (const auto& rule : *rules)
            if (!part_known(rule.anchor) || !part_known(rule.member) || !names_known(rule.anchor, rule.anchor_names) ||
                !names_known(rule.member, rule.member_names))
                throw LayoutError("layout: pad-gap rule names an unknown part or pad: " + rule.source);
    for (const auto& rule : problem.constraints.nearest_gaps) {
        if (!part_known(rule.anchor) || rule.members.empty() || !names_known(rule.anchor, rule.anchor_names))
            throw LayoutError("layout: nearest-gap rule names an unknown part or pad: " + rule.source);
        for (const std::size_t member : rule.members)
            if (!part_known(member)) throw LayoutError("layout: nearest-gap rule names an unknown member: " + rule.source);
    }
    for (const auto& rule : problem.constraints.face_pairs)
        if (!part_known(rule.first) || !part_known(rule.second))
            throw LayoutError("layout: face rule names an unknown part: " + rule.source);
    for (const auto& rule : problem.constraints.net_orders) {
        const bool known = part_known(rule.anchor) && part_known(rule.lead) && rule.net != no_net &&
                           static_cast<std::size_t>(rule.net) < problem.nets.size() &&
                           std::all_of(rule.rivals.begin(), rule.rivals.end(), part_known);
        if (!known) throw LayoutError("layout: net order names an unknown part or net: " + rule.source);
    }
    for (const auto& net : problem.nets)
        for (const auto& pin : net.pins)
            if (pin.part >= problem.parts.size() ||
                pin.pad >= problem.parts[pin.part].pad_nets.size())
                throw LayoutError("layout: net " + net.name + " names no pad");
}

}

void index_names(Variant& variant) {
    variant.names.clear();
    variant.name_boxes.clear();
    for (const auto& pad : variant.pads) {
        std::size_t slot = 0;
        while (slot < variant.names.size() && variant.names[slot] != pad.name) ++slot;
        if (slot == variant.names.size()) {
            variant.names.push_back(pad.name);
            variant.name_boxes.push_back(pad.box);
        } else {
            variant.name_boxes[slot] = united(variant.name_boxes[slot], pad.box);
        }
    }
}

const char* tie_name(Tie tie) {
    switch (tie) {
    case Tie::contract: return "contract";
    case Tie::authored: return "authored";
    case Tie::released: return "released";
    case Tie::signal: return "signal";
    case Tie::rail: return "rail";
    case Tie::shared: return "shared";
    case Tie::bridge: return "bridge";
    case Tie::path: return "path";
    case Tie::unattached: return "unattached";
    case Tie::none: break;
    }
    return "none";
}

void derive_ownership(Problem& problem, const Placement& placement, const HoldPolicy& policy, const Intent& intent) {
    problem_detail::OwnershipContext ctx{problem, placement, policy, intent};
    problem_detail::init_ownership_context(ctx);
    problem_detail::apply_path_links(ctx);
    problem_detail::build_crystal_signal_nets(ctx);
    problem_detail::build_divider_nodes(ctx);
    problem_detail::build_gate_drive_nodes(ctx);
    problem_detail::assign_all_parts_ownership(ctx);
    problem_detail::emit_divider_couplings(ctx);
    problem_detail::emit_gate_drive_couplings(ctx);
    problem_detail::emit_diff_pair_couplings(ctx);
    auto& gaps = problem.constraints.pad_gaps;
    gaps.insert(gaps.end(), ctx.holds.begin(), ctx.holds.end());
}

namespace {

Nm spacing_between_parts(const Problem& problem, std::size_t first, std::size_t second) {
    const Part& a = problem.parts[first];
    const Part& b = problem.parts[second];
    if (a.fixed && b.fixed) return 0;
    const Nm wanted = std::max(a.spacing, b.spacing);
    if (wanted <= 0) return 0;
    const std::size_t lo = std::min(first, second), hi = std::max(first, second);
    for (const SpacingLimit& limit : problem.constraints.spacing_limits)
        if (std::min(limit.first, limit.second) == lo && std::max(limit.first, limit.second) == hi)
            return std::min(wanted, limit.limit);
    return wanted;
}

}

void tighten_holds(Problem& problem, const Placement& placement, const HoldPolicy& policy) {
    for (auto& rule : problem.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid) continue;
        const Nm needed_gap = spacing_between_parts(problem, rule.anchor, rule.member);
        rule.limit = std::min(rule.limit + needed_gap,
                              std::max(rule.reach, pad_gap_length(problem, rule, placement)) + policy.hold_slack + needed_gap);
    }
}

std::optional<bool> mirrors_across_x(const Footprint& footprint) {
    const auto mirrored = [](Box box, bool across_x) {
        return across_x ? Box{-box.x1, box.y0, -box.x0, box.y1} : Box{box.x0, -box.y1, box.x1, -box.y0};
    };
    for (const bool across_x : {true, false}) {
        bool same = mirrored(footprint.top.gate_box, across_x) == footprint.bottom.gate_box &&
                    footprint.top.pads.size() == footprint.bottom.pads.size();
        for (std::size_t pad = 0; same && pad < footprint.top.pads.size(); ++pad)
            same = mirrored(footprint.top.pads[pad].box, across_x) == footprint.bottom.pads[pad].box;
        if (same) return across_x;
    }
    return std::nullopt;
}

bool pair_faced(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose,
                std::size_t member, const Pose& member_pose, bool or_under) {
    if (owner_pose.face == member_pose.face) return true;
    if (!or_under) return false;
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    const Box region = body ? *board.module_body : gate_at(problem, owner, owner_pose);
    return overlaps(gate_at(problem, member, member_pose), region);
}

bool face_neutral(const Problem& problem, std::size_t part) {
    const std::vector<PadShape>& pads = problem.footprints[problem.parts[part].footprint].top.pads;
    return !pads.empty() && std::all_of(pads.begin(), pads.end(), [](const PadShape& pad) { return pad.through; });
}

std::vector<std::vector<std::size_t>> path_groups(const Problem& problem) {
    const std::size_t count = problem.parts.size();
    std::vector<std::size_t> root(count);
    for (std::size_t part = 0; part < count; ++part) root[part] = part;
    const auto find = [&](std::size_t part) {
        while (root[part] != part) part = root[part] = root[root[part]];
        return part;
    };
    std::vector<char> linked(count, 0);
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (!rule.path) continue;
        linked[rule.anchor] = linked[rule.member] = 1;
        const std::size_t first = find(rule.anchor), second = find(rule.member);
        root[std::max(first, second)] = std::min(first, second);
    }
    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t part = 0; part < count; ++part)
        if (linked[part]) groups[find(part)].push_back(part);
    std::vector<std::vector<std::size_t>> out;
    for (auto& entry : groups) out.push_back(std::move(entry.second));
    return out;
}

Face path_face(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& group) {
    std::map<Face, std::vector<std::string>> held;
    double top = 0, rear = 0;
    for (const std::size_t part : group) {
        if (face_neutral(problem, part)) continue;
        const Part& item = problem.parts[part];
        const Face face = placement[part].face;
        if (item.fixed || item.connector || item.module) held[face].push_back(item.reference + " (fixed in place)");
        else if (item.top_only) held[Face::top].push_back(item.reference + " (top only)");
        else if (!problem.footprints[item.footprint].flippable) held[face].push_back(item.reference + " (no footprint for the other face)");
        const Box gate = gate_at(problem, part, placement[part]);
        (face == Face::top ? top : rear) += static_cast<double>(gate.width()) * static_cast<double>(gate.height());
    }
    if (held.size() > 1) {
        std::string named;
        for (const auto& [face, parts] : held)
            for (const std::string& part : parts) named += (named.empty() ? "" : ", ") + part + (face == Face::top ? " on top" : " on the rear");
        throw LayoutError("layout: a heavy-current path has surface-mount parts held to both faces, so it cannot lie on one: " + named);
    }
    if (!held.empty()) return held.begin()->first;
    return rear > top ? Face::bottom : Face::top;
}

Box hull_at(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& parts) {
    Box hull = gate_at(problem, parts.front(), placement[parts.front()]);
    for (const std::size_t part : parts) hull = united(hull, gate_at(problem, part, placement[part]));
    return hull;
}

Box pour_box(const PourRule& rule, const Pose& owner, const Board& board) {
    const Box4 plane = ground_plane_box(to_mm(board.origin.x), to_mm(board.origin.y), to_mm(board.width),
                                        to_mm(board.height), rule.edge_back);
    const Box4 extent = thermal_pour_extent({rule.local[0], rule.local[1], rule.local[2], rule.local[3]}, owner.face == Face::bottom,
                                            degrees_of(owner.turn), to_mm(owner.at.x), to_mm(owner.at.y), plane);
    return {nearest_nm(extent.x0), nearest_nm(extent.y0), nearest_nm(extent.x1), nearest_nm(extent.y1)};
}

Box gate_at(const Problem& problem, std::size_t part, const Pose& pose) {
    return placed(problem.footprints[problem.parts[part].footprint].on(pose.face).gate_box, pose.at, pose.turn);
}

Box body_at(const Problem& problem, std::size_t part, const Pose& pose) {
    return placed(problem.footprints[problem.parts[part].footprint].on(pose.face).body_box, pose.at, pose.turn);
}

Point corner_site(const Board& board, const CornerRule& rule) {
    const auto snapped = [&](Nm value) {
        if (rule.grid <= 0) return value;
        const Nm below = value / rule.grid - (value % rule.grid < 0 ? 1 : 0);
        const Nm rest = value - below * rule.grid;
        const bool up = 2 * rest > rule.grid || (2 * rest == rule.grid && below % 2 != 0);
        return (below + (up ? 1 : 0)) * rule.grid;
    };
    return {snapped((rule.east ? board.origin.x + board.width : board.origin.x) + rule.inset.x),
            snapped((rule.south ? board.origin.y + board.height : board.origin.y) + rule.inset.y)};
}

void validate(const Problem& problem, const Placement& placement) {
    if (placement.size() != problem.parts.size())
        throw LayoutError("layout: placement size differs from the part count");
    if (problem.board.width <= 0 || problem.board.height <= 0)
        throw LayoutError("layout: board has no area");
    validate_parts_and_reserves(problem);
    validate_footprints_and_pads(problem);
    validate_constraints_and_nets(problem);
}

}
