#include "pack_split_internal.hpp"

namespace schgen {
namespace {

void validate_counted_stamp(const std::vector<std::uint32_t>& cells, int nx,
                            int cc0, int rr0, int cc1, int rr1,
                            std::uint32_t v) {
    for (int r = rr0; r <= rr1; ++r) {
        const auto base = static_cast<std::size_t>(r) * static_cast<std::size_t>(nx);
        for (int c = cc0; c <= cc1; ++c) {
            const auto current = cells.at(base + static_cast<std::size_t>(c));
            if (!v && current == 0) {
                throw std::underflow_error("BreatheGrid: removing unoccupied cell");
            }
            if (v && current == std::numeric_limits<std::uint32_t>::max()) {
                throw std::overflow_error("BreatheGrid: occupancy count overflow");
            }
        }
    }
}

}

BreatheGrid::BreatheGrid(double board_w, double board_h, double cell,
                         double origin_x, double origin_y,
                         QuantizationCounts* counts, Mode mode)
    : cell_(cell), origin_x_(origin_x), origin_y_(origin_y), mode_(mode) {
    if (mode != Mode::Assignment && mode != Mode::Counted) {
        throw std::invalid_argument("BreatheGrid: invalid occupancy mode");
    }
    if (!std::isfinite(cell) || cell <= 0.0
        || !std::isfinite(origin_x) || !std::isfinite(origin_y)) {
        throw std::runtime_error("BreatheGrid: cell required");
    }
    nx_ = breathe_grid_extent(board_w, cell, counts);
    ny_ = breathe_grid_extent(board_h, cell, counts);
    if (nx_ <= 0 || ny_ <= 0) {
        throw std::runtime_error("BreatheGrid: board extent required");
    }
    const auto nx = static_cast<std::size_t>(nx_);
    const auto ny = static_cast<std::size_t>(ny_);
    if (nx > cells_.max_size() / ny) {
        throw std::overflow_error("BreatheGrid: allocation product exceeds vector capacity");
    }
    cells_.assign(nx * ny, 0);
}

void BreatheGrid::stamp(const Box4& box, int val, QuantizationCounts* counts) {
    if (mode_ == Mode::Counted && val != 0 && val != 1) {
        throw std::invalid_argument("BreatheGrid: counted stamp requires add/remove");
    }
    if (!(box.x0 <= box.x1 && box.y0 <= box.y1)) {
        throw std::invalid_argument("BreatheGrid: ordered box required");
    }
    const int c0 = breathe_stamp_index((box.x0 - origin_x_) / cell_, counts);
    const int r0 = breathe_stamp_index((box.y0 - origin_y_) / cell_, counts);
    const int c1 = breathe_stamp_index((box.x1 - origin_x_) / cell_, counts);
    const int r1 = breathe_stamp_index((box.y1 - origin_y_) / cell_, counts);
    if (c1 < 0 || r1 < 0 || c0 >= nx_ || r0 >= ny_) {
        return;
    }
    const int cc0 = std::max(0, c0);
    const int rr0 = std::max(0, r0);
    const int cc1 = std::min(nx_ - 1, c1);
    const int rr1 = std::min(ny_ - 1, r1);
    const std::uint32_t v = val ? 1 : 0;
    if (mode_ == Mode::Counted) {
        validate_counted_stamp(cells_, nx_, cc0, rr0, cc1, rr1, v);
    }
    for (int r = rr0; r <= rr1; ++r) {
        const auto base = static_cast<std::size_t>(r) * static_cast<std::size_t>(nx_);
        for (int c = cc0; c <= cc1; ++c) {
            auto& current = cells_.at(base + static_cast<std::size_t>(c));
            if (mode_ == Mode::Assignment) {
                current = v;
            } else if (v) {
                ++current;
            } else {
                --current;
            }
        }
    }
}

bool BreatheGrid::free(const Box4& box, QuantizationCounts* counts) const {
    if (!(box.x0 <= box.x1 && box.y0 <= box.y1)) {
        throw std::invalid_argument("BreatheGrid: ordered box required");
    }
    const double c0f = (box.x0 - origin_x_) / cell_;
    const double r0f = (box.y0 - origin_y_) / cell_;
    const double c1f = (box.x1 - origin_x_) / cell_;
    const double r1f = (box.y1 - origin_y_) / cell_;
    if (!std::isfinite(c0f) || !std::isfinite(r0f)
        || !std::isfinite(c1f) || !std::isfinite(r1f)) {
        throw std::invalid_argument("BreatheGrid: finite coordinate quotient required");
    }
    if (c0f < 0.0 || r0f < 0.0 || c1f >= static_cast<double>(nx_)
        || r1f >= static_cast<double>(ny_)) {
        return false;
    }
    const int c0 = breathe_free_index(c0f, counts);
    const int r0 = breathe_free_index(r0f, counts);
    const int c1 = breathe_free_index(c1f, counts);
    const int r1 = breathe_free_index(r1f, counts);
    for (int r = r0; r <= r1; ++r) {
        const auto base = static_cast<std::size_t>(r) * static_cast<std::size_t>(nx_);
        for (int c = c0; c <= c1; ++c) {
            if (cells_.at(base + static_cast<std::size_t>(c))) {
                return false;
            }
        }
    }
    return true;
}

double pair_gap(const Halo& a_reach, const Halo& a_inset, const Halo& b_reach,
                const Halo& b_inset, char axis, double floor,
                QuantizationCounts* counts) {
    return pack_pair_gap_precision4dp(
        std::max(floor, fanout_sep(a_reach, a_inset, b_reach, b_inset, axis)), counts);
}

std::vector<Comp> edge_components(char edge, double block_x, double block_y,
                                  double board_w, double board_h,
                                  int punch_mask,
                                  const std::vector<Comp>& comps,
                                  QuantizationCounts* counts) {
    std::vector<Comp> out;
    out.reserve(comps.size());
    for (Comp c : comps) {
        if (c.mask == punch_mask) {
            if (edge == 'N') {
                c.h = block_y + c.dy + c.h;
                c.dy = -block_y;
            } else if (edge == 'S') {
                c.h = board_h - block_y - c.dy;
            } else if (edge == 'W') {
                c.w = block_x + c.dx + c.w;
                c.dx = -block_x;
            } else if (edge == 'E') {
                c.w = board_w - block_x - c.dx;
            }
        }
        out.push_back(Comp{pack_edge_component_precision4dp(c.dx, counts),
                           pack_edge_component_precision4dp(c.dy, counts),
                           pack_edge_component_precision4dp(c.w, counts),
                           pack_edge_component_precision4dp(c.h, counts),
                           c.mask, c.reach, c.inset});
    }
    return out;
}

std::tuple<double, double, int, int> under_module_grid(double som_w,
                                                         double som_h, int n,
                                                         double inset,
                                                         QuantizationCounts* counts) {
    const double rw = std::max(1.0, som_w - 2.0 * inset);
    const double rh = std::max(1.0, som_h - 2.0 * inset);
    int cols = 1;
    int rows = 1;
    if (n != 0) {
        const double raw =
            pack_som_grid_precision0dp(std::sqrt(static_cast<double>(n) * rw / rh), counts);
        cols = std::max(1, pack_som_grid_trunc(
                               std::min(static_cast<double>(n), raw), counts));
        rows = std::max(1, n / cols + (n > 0 && n % cols != 0));
    }
    return {rw, rh, cols, rows};
}

std::vector<std::pair<double, double>> under_module_cells(
    double som_x, double som_y, double som_w, double som_h, int n,
    double inset, QuantizationCounts* counts) {
    if (n <= 0) {
        return {};
    }
    const double rx0 = som_x + inset;
    const double ry0 = som_y + inset;
    const auto grid = under_module_grid(som_w, som_h, n, inset, counts);
    const double rw = std::get<0>(grid);
    const double rh = std::get<1>(grid);
    const int cols = std::get<2>(grid);
    const int rows = std::get<3>(grid);
    std::vector<std::pair<double, double>> out;
    out.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        out.emplace_back(
            pack_som_cell_precision4dp(
                rx0 + rw * (static_cast<double>(i % cols) + 0.5) / static_cast<double>(cols),
                counts),
            pack_som_cell_precision4dp(
                ry0 + rh * (static_cast<double>(i / cols) + 0.5) / static_cast<double>(rows),
                counts));
    }
    return out;
}

std::vector<Comp> som_components(
    double origin_x, double origin_y, double radius,
    const std::vector<std::pair<double, double>>& cells,
    const std::vector<Box4>& bands, int bottom_mask, int punch_mask,
    QuantizationCounts* counts) {
    std::vector<Comp> out;
    out.reserve(cells.size() + bands.size());
    const double diam = pack_som_diameter_precision4dp(2.0 * radius, counts);
    for (const auto& cell : cells) {
        out.push_back(Comp{
            pack_som_component_pose_precision4dp(cell.first - radius - origin_x, counts),
            pack_som_component_pose_precision4dp(cell.second - radius - origin_y, counts),
            diam, diam, bottom_mask});
    }
    for (const Box4& band : bands) {
        out.push_back(Comp{
            pack_som_band_component_precision4dp(band.x0 - origin_x, counts),
            pack_som_band_component_precision4dp(band.y0 - origin_y, counts),
            pack_som_band_component_precision4dp(band.x1 - band.x0, counts),
            pack_som_band_component_precision4dp(band.y1 - band.y0, counts),
            punch_mask});
    }
    return out;
}

std::vector<Box4> som_keepout_rects(
    double som_x, double som_y, double som_w, double som_h, double occ_pad,
    const std::vector<std::tuple<double, double, double, double>>& connectors,
    double seat_band) {
    std::vector<Box4> out;
    out.push_back(Box4{som_x - occ_pad, som_y - occ_pad,
                       som_x + som_w + occ_pad, som_y + som_h + occ_pad});
    for (const auto& row : connectors) {
        const double jx = std::get<0>(row);
        const double jy = std::get<1>(row);
        const double jw = std::get<2>(row);
        const double jh = std::get<3>(row);
        out.push_back(Box4{som_x + jx - jw / 2.0 - seat_band,
                           som_y + jy - jh / 2.0 - seat_band,
                           som_x + jx + jw / 2.0 + seat_band,
                           som_y + jy + jh / 2.0 + seat_band});
    }
    return out;
}

Box4 som_core_rect(double som_x, double som_y, double som_w, double som_h,
                   double origin_x, double origin_y, double clearance) {
    const double ccx = som_w * clearance / 2.0;
    const double ccy = som_h * clearance / 2.0;
    return Box4{origin_x + som_x - ccx, origin_y + som_y - ccy,
                origin_x + som_x + som_w + ccx,
                origin_y + som_y + som_h + ccy};
}

std::vector<Comp> zone_components_assemble(
    const std::vector<Box4>& minor_boxes, const std::vector<Box4>& punch_boxes,
    int minor_mask, int punch_mask, QuantizationCounts* counts) {
    std::vector<Comp> out;
    if (const auto minor_union = boxes_union(minor_boxes)) {
        out.push_back(Comp{
            pack_zone_component_precision4dp(minor_union->x0, counts),
            pack_zone_component_precision4dp(minor_union->y0, counts),
            pack_zone_component_precision4dp(minor_union->x1 - minor_union->x0, counts),
            pack_zone_component_precision4dp(minor_union->y1 - minor_union->y0, counts),
            minor_mask});
    }
    for (const auto& box : punch_boxes) {
        out.push_back(Comp{
            pack_zone_component_precision4dp(box.x0, counts),
            pack_zone_component_precision4dp(box.y0, counts),
            pack_zone_component_precision4dp(box.x1 - box.x0, counts),
            pack_zone_component_precision4dp(box.y1 - box.y0, counts),
            punch_mask});
    }
    return out;
}

Box4 legalize_som_rect(double som_x, double som_y, double som_w, double som_h,
                       double pad) {
    return {som_x - pad, som_y - pad, som_x + som_w + pad,
            som_y + som_h + pad};
}

std::vector<Box4> legalize_mh_corners(double board_w, double board_h,
                                      double mh_ko) {
    if (mh_ko <= 0.0) {
        throw std::runtime_error("legalize_mh_corners: mh_ko required");
    }
    return {
        {0.0, 0.0, mh_ko, mh_ko},
        {board_w - mh_ko, 0.0, board_w, mh_ko},
        {board_w - mh_ko, board_h - mh_ko, board_w, board_h},
        {0.0, board_h - mh_ko, mh_ko, board_h},
    };
}

std::vector<std::tuple<std::string, double, double, double, double>>
module_connector_rects(
    double som_x, double som_y,
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        jacks,
    const std::map<std::string, std::string>& sheet_of_connector) {
    std::vector<std::tuple<std::string, double, double, double, double>> out;
    out.reserve(jacks.size());
    for (const auto& jack : jacks) {
        const std::string& ref = std::get<0>(jack);
        const auto sheet = sheet_of_connector.find(ref);
        if (sheet == sheet_of_connector.end()) {
            throw std::runtime_error(
                "module_connector_rects: no sheet carries module connector " + ref);
        }
        const std::string& name = sheet->second;
        const double jx = std::get<1>(jack);
        const double jy = std::get<2>(jack);
        const double jw = std::get<3>(jack);
        const double jh = std::get<4>(jack);
        out.emplace_back(name, som_x + jx - jw / 2.0, som_y + jy - jh / 2.0,
                         som_x + jx + jw / 2.0, som_y + jy + jh / 2.0);
    }
    return out;
}

std::vector<std::pair<double, double>> cout_column_centers(
    const Box4& inductor_out, double pad, double cout_gap,
    double template_clear, const std::vector<std::pair<double, double>>& halves,
    QuantizationCounts* counts) {
    std::vector<std::pair<double, double>> out;
    if (halves.empty()) {
        return out;
    }
    double hx = halves[0].first;
    for (const auto& half : halves) {
        hx = std::max(hx, half.first);
    }
    const double col_x = pack_cout_pose_precision4dp(inductor_out.x1 + cout_gap + pad + hx, counts);
    const double pad_cy = (inductor_out.y0 + inductor_out.y1) / 2.0;
    const double step = template_clear + pad;
    double total = 0.0;
    for (const auto& half : halves) {
        total += 2.0 * half.second;
    }
    total += step * static_cast<double>(halves.size() - 1);
    double y = pad_cy - total / 2.0;
    out.reserve(halves.size());
    for (const auto& half : halves) {
        const double cy = y + half.second;
        out.emplace_back(col_x, pack_cout_pose_precision4dp(cy, counts));
        y += 2.0 * half.second + step;
    }
    return out;
}

std::pair<double, double> bulk_cap_pose(
    double hf_ox, const Box4& hf_box, const std::string& direction, double gap,
    double hx, double hy, double inductor_left, double template_clear,
    QuantizationCounts* counts) {
    const double cy = direction == "D" ? (hf_box.y1 + gap + hy)
                                       : (hf_box.y0 - gap - hy);
    const double ox = std::min(hf_ox, inductor_left - template_clear - hx);
    return {pack_bulk_pose_precision4dp(ox, counts),
            pack_bulk_pose_precision4dp(cy, counts)};
}

Box4 canonical_plane_rect(double origin_x, double origin_y, double board_w,
                          double board_h, double edge_back,
                          QuantizationCounts* counts) {
    return Box4{pack_plane_bound_precision3dp(origin_x + edge_back, counts),
                pack_plane_bound_precision3dp(origin_y + edge_back, counts),
                pack_plane_bound_precision3dp(origin_x + board_w - edge_back, counts),
                pack_plane_bound_precision3dp(origin_y + board_h - edge_back, counts)};
}

Box4 isolation_void_rect(const Box4& court, double margin,
                         QuantizationCounts* counts) {
    return Box4{pack_isolation_bound_precision3dp(court.x0 - margin, counts),
                pack_isolation_bound_precision3dp(court.y0 - margin, counts),
                pack_isolation_bound_precision3dp(court.x1 + margin, counts),
                pack_isolation_bound_precision3dp(court.y1 + margin, counts)};
}

}
