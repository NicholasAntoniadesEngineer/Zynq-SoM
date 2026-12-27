#include "pcb_placement_internal.hpp"
#include "schgen/board_decision_policy.hpp"

#include <array>

namespace schgen::pcb_placement {
namespace {
constexpr NamedConstant daughter_part_clearance_mm{
    "daughter_part_clearance_mm", 0.20, "mm", "policy",
    "courtyard clearance between parts in fixed-outline zones preserving 0.10 mm routing lattice phase"};
constexpr NamedConstant daughter_zone_pad_mm{
    "daughter_zone_pad_mm", 0.10, "mm", "policy",
    "zone boundary padding in fixed-outline mode preserving 0.10 mm routing lattice phase"};
[[maybe_unused]] constexpr std::array pcb_placement_pack_local_registry{
    daughter_part_clearance_mm, daughter_zone_pad_mm};
}

PcbStageResult pack_zone(const Context &ctx, const Geometry &g,
                         const std::vector<std::string> &refs, double aspect,
                         const Rotations &rotations, const std::string &outer,
                         const std::set<std::string> &face,
                         const std::map<std::string, std::string> *sides) {
    const auto &so = sides ? *sides : g.side_of;
    double pc = ctx.in.floorplan.project.daughter_mode ? daughter_part_clearance_mm.value : ctx.clearance;
    const double pad = ctx.in.floorplan.project.daughter_mode ? daughter_zone_pad_mm.value : zone_pad;
    std::vector<std::string> top, bottom;
    for (const auto &r : refs)
        (face.count(r) || so.at(r) == "bottom" ? bottom : top).push_back(r);
    auto rotation = [&](const std::string &r) {
        auto it = rotations.find(r);
        return it == rotations.end() ? 0 : it->second;
    };
    auto halo = [&](const std::string &r) {
        return grow_rect(turn_box(g.bbox_of.at(r), rotation(r)), pc / 2);
    };
    auto fan = [&](const std::string &r) {
        auto np =
            static_cast<int>(pad_names_from_text(ctx.pool.at(g.resolvable.at(r))->bytes).size());
        double n = np >= 3 ? need(np) : pc;
        return std::make_pair(n > pc ? std::max(0., ctx.credit(n) - pc) : 0., passive(r, np));
    };
    auto items = [&](const std::vector<std::string> &rs, bool turned = true) {
        std::vector<ShelfItem> out;
        for (const auto &r : rs) {
            auto [extra, cp] = fan(r);
            out.push_back({r, turned ? halo(r) : grow_rect(g.bbox_of.at(r), pc / 2), extra, cp, ctx.field(r)});
        }
        return out;
    };
    auto thru = [&](const std::string &r) {
        return has_thru_pads_from_text(ctx.pool.at(g.resolvable.at(r))->bytes);
    };
    auto shadow = [&](std::vector<ShelfOcc> &blockers, const std::string &r, const Box4 &placed) {
        const rules::FieldExposure field = ctx.field(r);
        if (field.source || field.sensitive)
            blockers.push_back({placed, 0, false, field});
    };
    auto offsets = [](const ShelfPacked &packed) {
        Offsets out;
        for (const auto &[r, x, y] : packed.placed)
            out[r] = {x, y};
        return out;
    };
    PcbStageResult result;
    if (!rotations.empty() && !outer.empty()) {
        std::vector<std::pair<std::string, bool>> conn;
        std::vector<std::string> rt, rb;
        for (const auto &r : top) {
            if (rotations.count(r))
                conn.push_back({r, false});
            else
                rt.push_back(r);
        }
        for (const auto &r : bottom) {
            if (rotations.count(r))
                conn.push_back({r, true});
            else
                rb.push_back(r);
        }
        bool horizontal = outer == "N" || outer == "S";
        std::sort(conn.begin(), conn.end(), [&](const auto &a, const auto &b) {
            auto x = halo(a.first), y = halo(b.first);
            double aw = horizontal ? x.x1 - x.x0 : x.y1 - x.y0,
                   bw = horizontal ? y.x1 - y.x0 : y.y1 - y.y0;
            return std::make_pair(-aw, a.first) < std::make_pair(-bw, b.first);
        });
        double cursor = pad, depth = 0;
        for (const auto &[r, bot] : conn) {
            auto h = halo(r);
            double w = h.x1 - h.x0, height = h.y1 - h.y0;
            auto &dst = bot ? result.bottom : result.top;
            dst[r] = {placement_connector_pose_precision4dp((horizontal ? cursor : pad) - h.x0, &ctx.quantization),
                      placement_connector_pose_precision4dp((horizontal ? pad : cursor) - h.y0, &ctx.quantization)};
            cursor += (horizontal ? w : height) + pc;
            depth = std::max(depth, pad + (horizontal ? height : w));
        }
        double behind = depth + 2, area = 0;
        for (const auto *list : {&rt, &rb})
            for (const auto &r : *list) {
                auto b = g.bbox_of.at(r);
                area += (b.x1 - b.x0 + pc) * (b.y1 - b.y0 + pc);
            }
        double target = connector_target_w(std::max(cursor, 8.), pad, area, board_decision_policy::zone_pack_fill, aspect);
        auto t = shelf_pack(items(rt, false), target, {}, pad, &ctx.quantization);
        std::vector<ShelfOcc> blockers;
        for (const auto &[r, x, y] : t.placed) {
            if (thru(r))
                blockers.push_back(
                    {offset_rect(grow_rect(g.bbox_of.at(r), pc / 2), x + (horizontal ? 0 : behind),
                                 y + (horizontal ? behind : 0)),
                     0, false});
            else
                shadow(blockers, r, offset_rect(grow_rect(g.bbox_of.at(r), pc / 2), x, y));
        }
        auto b = shelf_pack(items(rb, false), target, blockers, pad, &ctx.quantization);
        for (const auto &[r, x, y] : t.placed)
            result.top[r] = {placement_behind_pose_precision4dp(x + (horizontal ? 0 : behind), &ctx.quantization),
                             placement_behind_pose_precision4dp(y + (horizontal ? behind : 0), &ctx.quantization)};
        for (const auto &[r, x, y] : b.placed)
            result.bottom[r] = {placement_behind_pose_precision4dp(x + (horizontal ? 0 : behind), &ctx.quantization),
                                placement_behind_pose_precision4dp(y + (horizontal ? behind : 0), &ctx.quantization)};
        result.w = result.h = pad;
        for (const auto *map : {&result.top, &result.bottom})
            for (const auto &[r, p] : *map) {
                auto b = turn_box(g.bbox_of.at(r), rotation(r));
                result.w = std::max(result.w, p.first + b.x1 + pc / 2);
                result.h = std::max(result.h, p.second + b.y1 + pc / 2);
            }
        result.w = placement_pack_extent_precision4dp(result.w + pad, &ctx.quantization);
        result.h = placement_pack_extent_precision4dp(result.h + pad, &ctx.quantization);
        if (outer == "S" || outer == "E")
            for (auto *map : {&result.top, &result.bottom})
                for (auto &[r, p] : *map) {
                    auto b = turn_box(g.bbox_of.at(r), rotation(r));
                    if (outer == "S")
                        p.second = placement_edge_mirror_pose_precision4dp(result.h - (p.second + b.y1) - b.y0, &ctx.quantization);
                    else
                        p.first = placement_edge_mirror_pose_precision4dp(result.w - (p.first + b.x1) - b.x0, &ctx.quantization);
                }
        return result;
    }
    double area = 0;
    for (const auto &r : refs) {
        auto b = g.bbox_of.at(r);
        area += (b.x1 - b.x0 + pc) * (b.y1 - b.y0 + pc);
    }
    const double fill = ctx.in.floorplan.project.daughter_mode ? 0.90 : board_decision_policy::zone_pack_fill;
    double target = zone_target_w(area, fill, aspect, 8.);
    std::vector<std::string> buttons;
    std::optional<double> button_gap;
    for (const auto &r : top) {
        const auto &part = ctx.by_ref.at(r);
        const ControlGridFact *grid_fact = part_fact_for(ctx.in.floorplan.project.control_grid, part.value, part.footprint);
        if (!grid_fact)
            continue;
        if (button_gap && *button_gap != grid_fact->button_gap_mm)
            throw PcbZoneInfeasible("control grid parts of zone disagree on the button gap: " + r);
        button_gap = grid_fact->button_gap_mm;
        buttons.push_back(r);
    }
    double tw, th;
    if (buttons.size() >= 2) {
        std::vector<std::tuple<std::string, double, double, double, double>> rows;
        for (const auto &r : buttons) {
            auto b = g.bbox_of.at(r);
            rows.emplace_back(r, b.x0, b.y0, b.x1, b.y1);
        }
        auto grid = grid_controls(rows, target, *button_gap, pad, pc, &ctx.quantization);
        std::vector<ShelfOcc> blockers;
        for (auto b : grid.occ)
            blockers.push_back({b, 0, false});
        for (const auto &[r, x, y] : grid.offs) {
            result.top[r] = {x, y};
            int n = static_cast<int>(
                pad_names_from_text(ctx.pool.at(g.resolvable.at(r))->bytes).size());
            blockers.push_back({offset_rect(grow_rect(g.bbox_of.at(r), pc / 2), x, y),
                                std::max(0., ctx.credit(n >= 3 ? need(n) : pc) - pc),
                                passive(r, n)});
        }
        std::vector<std::string> rest;
        for (const auto &r : top)
            if (std::find(buttons.begin(), buttons.end(), r) == buttons.end())
                rest.push_back(r);
        auto pack = shelf_pack(items(rest), target, blockers, pad, &ctx.quantization);
        for (const auto &[r, p] : offsets(pack))
            result.top[r] = p;
        tw = std::max(grid.packed_w, pack.packed_w);
        th = std::max(grid.packed_h, pack.packed_h);
    } else {
        auto pack = shelf_pack(items(top), target, {}, pad, &ctx.quantization);
        result.top = offsets(pack);
        tw = pack.packed_w;
        th = pack.packed_h;
    }
    std::vector<ShelfOcc> blockers;
    for (const auto &r : top) {
        auto p = result.top.at(r);
        if (thru(r))
            blockers.push_back(
                {offset_rect(grow_rect(g.bbox_of.at(r), pc / 2), p.first, p.second), 0, false});
        else
            shadow(blockers, r, offset_rect(halo(r), p.first, p.second));
    }
    auto pack = shelf_pack(items(bottom), target, blockers, pad, &ctx.quantization);
    result.bottom = offsets(pack);
    result.w = placement_pack_extent_precision4dp(std::max(tw, pack.packed_w), &ctx.quantization);
    result.h = placement_pack_extent_precision4dp(std::max(th, pack.packed_h), &ctx.quantization);
    return result;
}
} // namespace schgen::pcb_placement
