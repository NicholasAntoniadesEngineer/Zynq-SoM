#include "pack_split_internal.hpp"

namespace schgen {
namespace {

double occ_gap(bool is_cp, double extra, bool r_cp, double r_extra) {
    const double a = is_cp ? 0.0 : r_extra;
    const double b = r_cp ? 0.0 : extra;
    return std::max(a, b);
}

double shelf_gap(const ShelfItem& item, const ShelfOcc& occupant) {
    return occupant.opposite_field
        ? 0.0
        : occ_gap(item.is_cp, item.extra, occupant.is_cp, occupant.extra);
}

bool shelf_free(double x0, double y0, double x1, double y1, double w_lim,
                const ShelfItem& item, double zone_pad,
                const std::vector<ShelfOcc>& occ) {
    if (x1 > zone_pad + w_lim + 1e-6) {
        return false;
    }
    for (const ShelfOcc& r : occ) {
        if (!shelf_blocks(r, item)) {
            continue;
        }
        const double g = shelf_gap(item, r);
        if (!(x1 + g <= r.box.x0 || r.box.x1 + g <= x0
              || y1 + g <= r.box.y0 || r.box.y1 + g <= y0)) {
            return false;
        }
    }
    return true;
}

void sort_shelf_items(std::vector<ShelfItem>& order) {
    std::stable_sort(order.begin(), order.end(),
                     [](const ShelfItem& a, const ShelfItem& b) {
                         const double ah = a.halo.y1 - a.halo.y0;
                         const double bh = b.halo.y1 - b.halo.y0;
                         if (ah != bh) {
                             return ah > bh;
                         }
                         const double aw = a.halo.x1 - a.halo.x0;
                         const double bw = b.halo.x1 - b.halo.x0;
                         if (aw != bw) {
                             return aw > bw;
                         }
                         return a.ref < b.ref;
                     });
}

void collect_shelf_candidates(const std::vector<ShelfOcc>& occ,
                              const ShelfItem& item, double zone_pad,
                              double hw, double w_lim,
                              std::vector<double>& xcand,
                              std::vector<double>& ys) {
    std::vector<double> xs{zone_pad};
    ys.assign(1, zone_pad);
    for (const ShelfOcc& r : occ) {
        if (!shelf_blocks(r, item)) {
            continue;
        }
        const double g = shelf_gap(item, r);
        xs.push_back(r.box.x1 + g);
        ys.push_back(r.box.y1 + g);
    }
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    xcand.clear();
    for (double x : xs) {
        if (x + hw <= zone_pad + w_lim + 1e-6) {
            xcand.push_back(x);
        }
    }
}

std::optional<std::pair<double, double>> find_shelf_slot(
    double hw, double hh, double w_lim, const ShelfItem& item, double zone_pad,
    const std::vector<ShelfOcc>& occ) {
    std::vector<double> xcand;
    std::vector<double> ys;
    collect_shelf_candidates(occ, item, zone_pad, hw, w_lim, xcand, ys);
    for (double y : ys) {
        for (double x : xcand) {
            if (shelf_free(x, y, x + hw, y + hh, w_lim, item, zone_pad, occ)) {
                return std::make_pair(x, y);
            }
        }
    }
    return std::nullopt;
}

double max_control_cell(
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        items,
    double button_gap) {
    double cell = 0.0;
    for (const auto& row : items) {
        const double bw = std::get<3>(row) - std::get<1>(row);
        const double bh = std::get<4>(row) - std::get<2>(row);
        cell = std::max(cell, std::max(bw + button_gap, bh + button_gap));
    }
    return cell;
}

}

bool shelf_blocks(const ShelfOcc& occupant, const ShelfItem& item) {
    return !occupant.opposite_field || rules::fields_couple(*occupant.opposite_field, item.field);
}

ShelfPacked shelf_pack(const std::vector<ShelfItem>& items, double target_w,
                       const std::vector<ShelfOcc>& blockers, double zone_pad,
                       QuantizationCounts* counts) {
    std::vector<ShelfItem> order = items;
    sort_shelf_items(order);
    std::vector<ShelfOcc> occ = blockers;
    std::vector<std::tuple<std::string, double, double>> placed;
    placed.reserve(order.size());
    double used_w = zone_pad;
    double used_h = zone_pad;
    for (const ShelfItem& it : order) {
        const double hw = it.halo.x1 - it.halo.x0;
        const double hh = it.halo.y1 - it.halo.y0;
        const double w_lim = std::max(target_w, hw);
        const auto slot = find_shelf_slot(hw, hh, w_lim, it, zone_pad, occ);
        if (!slot.has_value()) {
            throw std::runtime_error("shelf_pack: no free slot for " + it.ref);
        }
        const double sx = slot->first;
        const double sy = slot->second;
        occ.push_back(ShelfOcc{
            Box4{sx, sy, sx + hw, sy + hh}, it.extra, it.is_cp, std::nullopt});
        placed.emplace_back(it.ref,
                            pack_shelf_pose_precision4dp(sx - it.halo.x0, counts),
                            pack_shelf_pose_precision4dp(sy - it.halo.y0, counts));
        used_w = std::max(used_w, sx + hw);
        used_h = std::max(used_h, sy + hh);
    }
    return ShelfPacked{
        std::move(placed),
        pack_shelf_extent_precision4dp(std::max(used_w, zone_pad) + zone_pad, counts),
        pack_shelf_extent_precision4dp(std::max(used_h, zone_pad) + zone_pad, counts)};
}

GridControls grid_controls(
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        items,
    double target_w, double button_gap, double zone_pad, double place_clear,
    QuantizationCounts* counts) {
    if (items.empty()) {
        throw std::runtime_error("grid_controls: refs required");
    }
    const double cell = max_control_cell(items, button_gap);
    if (cell == 0.0) {
        throw std::runtime_error("grid_controls: cell required");
    }
    if (items.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::out_of_range("grid_controls: item count must fit int");
    }
    const int n = static_cast<int>(items.size());
    const int fit = pack_control_fit_trunc(target_w / cell, counts);
    const int cols = std::max(1, std::min(n, fit == 0 ? 1 : fit));
    auto order = items;
    std::stable_sort(order.begin(), order.end(),
                     [](const auto& a, const auto& b) {
                         return std::get<0>(a) < std::get<0>(b);
                     });
    GridControls out;
    out.offs.reserve(order.size());
    out.occ.reserve(order.size());
    for (int i = 0; i < static_cast<int>(order.size()); ++i) {
        const auto& row = order[static_cast<std::size_t>(i)];
        const int cx = i % cols;
        const int cy = i / cols;
        const double x0 = zone_pad + static_cast<double>(cx) * cell;
        const double y0 = zone_pad + static_cast<double>(cy) * cell;
        const double bx0 = std::get<1>(row);
        const double by0 = std::get<2>(row);
        const double fw = (std::get<3>(row) - bx0) + place_clear;
        const double fh = (std::get<4>(row) - by0) + place_clear;
        const double ox = x0 + (cell - fw) / 2.0 - bx0 + place_clear / 2.0;
        const double oy = y0 + (cell - fh) / 2.0 - by0 + place_clear / 2.0;
        out.offs.emplace_back(std::get<0>(row),
                              pack_control_pose_precision4dp(ox, counts),
                              pack_control_pose_precision4dp(oy, counts));
        out.occ.push_back(Box4{x0, y0, x0 + cell, y0 + cell});
    }
    const int rows = n / cols + (n % cols != 0);
    out.packed_w = zone_pad + static_cast<double>(cols) * cell;
    out.packed_h = zone_pad + static_cast<double>(rows) * cell;
    return out;
}

std::vector<int> pack_interior_order(const std::vector<std::string>& names,
                                     const std::vector<int>& tiers,
                                     const std::vector<double>& conn,
                                     const std::vector<double>& area) {
    if (names.size() != tiers.size() || names.size() != conn.size()
        || names.size() != area.size()) {
        throw std::runtime_error(
            "pack_interior_order: names/tiers/conn/area required same length");
    }
    std::vector<int> order(static_cast<int>(names.size()));
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int left, int right) {
        const std::size_t i = static_cast<std::size_t>(left);
        const std::size_t j = static_cast<std::size_t>(right);
        if (tiers[i] != tiers[j]) {
            return tiers[i] < tiers[j];
        }
        if (conn[i] != conn[j]) {
            return conn[i] > conn[j];
        }
        if (area[i] != area[j]) {
            return area[i] > area[j];
        }
        return names[i] < names[j];
    });
    return order;
}

double pack_conn_weight(const std::vector<double>& aff_weights,
                        double som_pull) {
    double total = 0.0;
    for (double weight : aff_weights) {
        total += weight;
    }
    return total + 3.0 * som_pull;
}

std::vector<std::pair<std::string, std::vector<std::string>>> nets_by_sheet(
    const std::vector<std::pair<std::string, std::vector<std::string>>>&
        net_sheets) {
    auto ordered = net_sheets;
    std::sort(ordered.begin(), ordered.end(),
              [](const auto& left, const auto& right) {
                  return left.first < right.first;
              });
    std::vector<std::pair<std::string, std::vector<std::string>>> out;
    std::unordered_map<std::string, std::size_t> index;
    for (auto& row : ordered) {
        std::vector<std::string> sheets = row.second;
        std::sort(sheets.begin(), sheets.end());
        sheets.erase(std::unique(sheets.begin(), sheets.end()), sheets.end());
        for (const auto& sheet : sheets) {
            const auto found = index.find(sheet);
            if (found == index.end()) {
                index.emplace(sheet, out.size());
                out.emplace_back(sheet, std::vector<std::string>{row.first});
            } else {
                out[found->second].second.push_back(row.first);
            }
        }
    }
    return out;
}

double zone_target_w(double tot_area, double fill, double aspect,
                     double floor_mm) {
    return std::max(floor_mm, std::sqrt(tot_area * fill)) * aspect;
}

double connector_target_w(double row_span, double zone_pad, double tot_area,
                          double fill, double aspect) {
    return std::max(row_span - zone_pad, std::sqrt(tot_area * fill) * aspect);
}

std::pair<double, double> row_extent(const std::vector<Box4>& boxes,
                                     double zone_pad, QuantizationCounts* counts) {
    if (boxes.empty()) {
        throw std::runtime_error("row_extent: boxes required");
    }
    double max_x1 = boxes[0].x1;
    double max_y1 = boxes[0].y1;
    for (const auto& box : boxes) {
        max_x1 = std::max(max_x1, box.x1);
        max_y1 = std::max(max_y1, box.y1);
    }
    return {pack_row_extent_precision4dp(max_x1 + zone_pad, counts),
            pack_row_extent_precision4dp(max_y1 + zone_pad, counts)};
}

std::optional<std::vector<std::string>> topo_order(
    const std::vector<std::string>& parts,
    const std::vector<std::pair<std::string, std::vector<std::string>>>& deps) {
    std::set<std::string> part_set(parts.begin(), parts.end());
    std::map<std::string, std::set<std::string>> dep_map;
    for (const auto& row : deps) {
        dep_map[row.first].insert(row.second.begin(), row.second.end());
    }
    std::map<std::string, int> indeg;
    std::vector<std::string> ready;
    for (const auto& part : part_set) {
        const auto it = dep_map.find(part);
        const int deg = (it == dep_map.end()) ? 0 : static_cast<int>(it->second.size());
        indeg[part] = deg;
        if (deg == 0) {
            ready.push_back(part);
        }
    }
    std::sort(ready.begin(), ready.end());
    std::vector<std::string> sorted_parts(part_set.begin(), part_set.end());
    std::vector<std::string> out;
    while (!ready.empty()) {
        const std::string part = ready.front();
        ready.erase(ready.begin());
        out.push_back(part);
        for (const auto& other : sorted_parts) {
            const auto it = dep_map.find(other);
            if (it != dep_map.end() && it->second.count(part) != 0) {
                indeg[other] -= 1;
                if (indeg[other] == 0) {
                    ready.push_back(other);
                }
            }
        }
        std::sort(ready.begin(), ready.end());
    }
    if (out.size() != part_set.size()) {
        return std::nullopt;
    }
    return out;
}

int interior_tier(bool module_face, bool exclusive) {
    if (module_face) {
        return 0;
    }
    if (exclusive) {
        return 1;
    }
    return 2;
}

double block_area(double w, double h, QuantizationCounts* counts) {
    return pack_block_area_precision1dp(w * h, counts);
}

double cross_budget(double board_w, double board_h, double n_sub, double k) {
    const double area = board_w * board_h;
    if (area < 0.0) {
        throw std::runtime_error("cross_budget: area must be non-negative");
    }
    return k * std::sqrt(area) * n_sub;
}

double relax_pad(int scale, double step) {
    if (scale < 0) {
        throw std::runtime_error("relax_pad: scale required");
    }
    return static_cast<double>(scale) * step;
}

double template_clear_pad(double clearance, double margin, double pad) {
    return (clearance + margin) + pad;
}

}
