#pragma once

#include "route_power_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace schgen::route::power_detail {

inline bool is_bare_cell(const LayerSurvey& survey, const Rail& rail, std::size_t at) {
    if (survey.shut[at] || rail.sensed[at]) return false;
    const auto& foreign = survey.foreign[at];
    if (foreign.empty()) return true;
    for (const int other : foreign)
        if (other != rail.net) return false;
    return true;
}

template <typename Visit>
void grid_within(const Grid& grid, std::size_t at, std::int64_t reach, Visit visit) {
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    const std::size_t urow = at / ucols;
    const std::int64_t row = static_cast<std::int64_t>(urow);
    const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
    const std::int64_t r0 = row > reach ? row - reach : 0;
    const std::int64_t r1 = row + reach < grid.rows ? row + reach : grid.rows - 1;
    const std::int64_t c0 = col > reach ? col - reach : 0;
    const std::int64_t c1 = col + reach < grid.columns ? col + reach : grid.columns - 1;
    for (std::int64_t r = r0; r <= r1; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c) visit(off + static_cast<std::size_t>(c));
    }
}

template <typename Visit>
void grid_around(const Grid& grid, std::size_t at, Visit visit) {
    grid_within(grid, at, 1, visit);
}

struct PendingSeat {
    std::size_t rail_index = 0;
    std::size_t seat_index = 0;
    std::int64_t column = 0;
    std::int64_t row = 0;
    int tier = 0;
    double magnitude = 0;
};

struct ReachSatCell {
    double mem = 0.0;
    std::int32_t claims = 0;
    std::int32_t firm = 0;
};

struct ReachEvalParams {
    const std::uint8_t* flags = nullptr;
    const double* mem = nullptr;
    const int* claims = nullptr;
    const int* firm = nullptr;
    const char* claimed = nullptr;
    const ReachSatCell* sat = nullptr;
    std::size_t sat_stride = 0;
    std::int64_t least = 0;
    bool settled = false;
    double press = 0.0;
    double pinch = 0.0;
    bool unit_reach = false;
    std::int64_t cols = 0;
    std::int64_t rows = 0;
    std::size_t ucols = 0;
    std::uint32_t sweep = 0;
    std::uint32_t cost_epoch = 0;
};

void recover_orphaned_rails(std::vector<Rail>& rails, std::vector<int>& claims, std::vector<int>& firm,
                            const std::vector<std::size_t>& order, Nm least_width,
                            const std::function<Nm(int, double)>& needs_fn,
                            const std::function<void(Rail&)>& lift_fn,
                            const std::function<bool(Rail&)>& root_again_fn,
                            const std::function<void(Rail&)>& reach_swell_fn);

}
