#include "route_power_plan_internal.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace schgen::route {
namespace {

constexpr NamedConstant relief_shy_pinch_limit{"relief_shy_pinch_limit", 500000, "nm", "policy",
    "pour width shortfall threshold below which local pinch relief allows relief_shy_extra_depth additional cell-borrowing steps from spacious neighbours"};
constexpr NamedConstant relief_shy_extra_depth{"relief_shy_extra_depth", 1, "cells", "policy",
    "additional local cell-borrowing depth and relief round headroom allowed when a pour is shy by less than relief_shy_pinch_limit"};
[[maybe_unused]] constexpr std::array route_power_plan_local_registry{relief_shy_pinch_limit, relief_shy_extra_depth};

}

namespace power_detail {
namespace {

Nm lacking_copper(const PowerPlan& judged) {
    Nm sum = 0;
    for (const RailReport& rail : judged.rails) sum += std::max<Nm>(0, rail.needed - rail.corridor);
    return sum;
}

std::size_t seated_count(const PowerPlan& judged) {
    std::size_t sum = 0;
    for (const RailReport& rail : judged.rails) sum += rail.joined;
    return sum;
}

void push_unique_rail(std::vector<int>& out, int who) {
    if (std::find(out.begin(), out.end(), who) == out.end()) out.push_back(who);
}

bool owner_around_clear(const int* owner, std::int64_t col, std::int64_t row,
                        std::int64_t cols, std::int64_t rows, int rail) {
    const std::int64_t r0 = row > 0 ? row - 1 : 0;
    const std::int64_t r1 = row + 1 < rows ? row + 1 : rows - 1;
    const std::int64_t c0 = col > 0 ? col - 1 : 0;
    const std::int64_t c1 = col + 1 < cols ? col + 1 : cols - 1;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    for (std::int64_t r = r0; r <= r1; ++r) {
        const int* row_ptr = owner + static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c) {
            const int who = row_ptr[c];
            if (who != unowned && who != rail) return false;
        }
    }
    return true;
}

bool foreign_allows(const LayerSurvey& survey, int net, std::size_t at) {
    const auto& foreign = survey.foreign[at];
    if (foreign.empty()) return true;
    for (const int other : foreign)
        if (other != net) return false;
    return true;
}

std::vector<int> flood_initial_owner(const Grid& grid, std::size_t cells, const LayerSurvey& survey, const std::vector<Rail>& rails) {
    std::vector<int> owner(cells, unowned);
    for (std::size_t index = 0; index < rails.size(); ++index) {
        const char* owned = rails[index].owned.data();
        const int rail = static_cast<int>(index);
        for (std::size_t at = 0; at < cells; ++at)
            if (owned[at]) owner[at] = rail;
    }
    const std::int64_t cols = grid.columns, rows = grid.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const char* shut = survey.shut.data();
    std::vector<std::size_t> spread_order(rails.size());
    for (std::size_t index = 0; index < spread_order.size(); ++index) spread_order[index] = index;
    std::stable_sort(spread_order.begin(), spread_order.end(), [&](std::size_t a, std::size_t b) {
        const Rail& one = rails[a];
        const Rail& two = rails[b];
        const bool one_heavy = one.heaviest >= constants::plane_min_amps.value;
        const bool two_heavy = two.heaviest >= constants::plane_min_amps.value;
        if (one_heavy != two_heavy) return one_heavy;
        if (one.heaviest != two.heaviest) return one.heaviest > two.heaviest;
        if (one.trunk != two.trunk) return one.trunk > two.trunk;
        return one.sought > two.sought;
    });
    std::vector<std::vector<std::size_t>> frontiers(rails.size()), next_frontiers(rails.size());
    int* owner_ptr = owner.data();
    for (std::int64_t r = 0; r < rows; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = 0; c < cols; ++c) {
            const std::size_t at = off + static_cast<std::size_t>(c);
            const int who = owner_ptr[at];
            if (who == unowned) continue;
            const bool boundary = (c + 1 < cols && owner_ptr[at + 1] == unowned) ||
                                  (r + 1 < rows && owner_ptr[at + ucols] == unowned) ||
                                  (c > 0 && owner_ptr[at - 1] == unowned) ||
                                  (r > 0 && owner_ptr[at - ucols] == unowned);
            if (boundary) frontiers[static_cast<std::size_t>(who)].push_back(at);
        }
    }
    bool expanded = true;
    while (expanded) {
        expanded = false;
        for (const std::size_t index : spread_order) {
            const int rail = static_cast<int>(index);
            const int net = rails[index].net;
            const char* sensed = rails[index].sensed.data();
            const std::size_t wave_steps = rails[index].heaviest >= constants::plane_min_amps.value
                ? std::min<std::size_t>(side_x.size(), std::max<std::size_t>(1, static_cast<std::size_t>(rails[index].trunk)))
                : std::size_t{1};
            const auto try_expand = [&](std::size_t dest, std::int64_t dcol, std::int64_t drow, std::vector<std::size_t>& nxt) {
                if (owner_ptr[dest] != unowned || shut[dest] || sensed[dest]) return;
                if (!owner_around_clear(owner_ptr, dcol, drow, cols, rows, rail)) return;
                if (!foreign_allows(survey, net, dest)) return;
                owner_ptr[dest] = rail;
                nxt.push_back(dest);
                expanded = true;
            };
            for (std::size_t pass = 0; pass < wave_steps; ++pass) {
                std::vector<std::size_t>& cur = frontiers[index];
                std::vector<std::size_t>& nxt = next_frontiers[index];
                nxt.clear();
                for (const std::size_t at : cur) {
                    const std::size_t urow = at / ucols;
                    const std::int64_t row = static_cast<std::int64_t>(urow);
                    const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
                    if (col + 1 < cols) try_expand(at + 1, col + 1, row, nxt);
                    if (row + 1 < rows) try_expand(at + ucols, col, row + 1, nxt);
                    if (col > 0) try_expand(at - 1, col - 1, row, nxt);
                    if (row > 0) try_expand(at - ucols, col, row - 1, nxt);
                }
                cur.swap(nxt);
                if (cur.empty()) break;
            }
        }
    }
    return owner;
}

bool borrow_cell_ok(const Grid& grid, const LayerSurvey& survey, const Rail& tight_rail, const int* trial,
                    int tight, const char* donor_flags, int single_donor, const int* pinned, bool claim_free,
                    std::int64_t col, std::int64_t row, std::size_t at) {
    if (trial[at] != unowned || survey.shut[at] || tight_rail.sensed[at]) return false;
    const std::int64_t r0 = row > 0 ? row - 1 : 0;
    const std::int64_t r1 = row + 1 < grid.rows ? row + 1 : grid.rows - 1;
    const std::int64_t c0 = col > 0 ? col - 1 : 0;
    const std::int64_t c1 = col + 1 < grid.columns ? col + 1 : grid.columns - 1;
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    bool mine = false, theirs = false;
    for (std::int64_t r = r0; r <= r1; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        const int* row_trial = trial + off;
        const int* row_pinned = pinned + off;
        for (std::int64_t c = c0; c <= c1; ++c) {
            const int who = row_trial[c];
            if (who == unowned) continue;
            if (who == tight) {
                mine = true;
            } else if (single_donor >= 0 ? (who == single_donor) : (who >= 0 && donor_flags[who] != 0)) {
                if (row_pinned[c] == who) return false;
                theirs = true;
            } else {
                return false;
            }
        }
    }
    if (!mine || (!theirs && !claim_free)) return false;
    return foreign_allows(survey, tight_rail.net, at);
}

bool borrow_step(const Grid& grid, const LayerSurvey& survey, const std::vector<Rail>& rails,
                 std::vector<int>& trial, int tight, const std::vector<int>& donors,
                 const std::vector<std::size_t>* mask_cells, const std::vector<int>& pinned, bool claim_free = false) {
    const int single_donor = donors.size() == 1 ? donors.front() : unowned;
    std::vector<char> donor_flags;
    if (single_donor < 0) {
        donor_flags.assign(rails.size(), 0);
        for (const int who : donors)
            if (who >= 0 && static_cast<std::size_t>(who) < donor_flags.size()) donor_flags[static_cast<std::size_t>(who)] = 1;
    }
    const char* donor_ptr = donor_flags.data();
    const Rail& tight_rail = rails[static_cast<std::size_t>(tight)];
    const int* trial_ptr = trial.data();
    const int* pinned_ptr = pinned.data();
    const std::int64_t cols = grid.columns, rows = grid.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    std::vector<std::size_t> gained;
    if (mask_cells != nullptr) {
        for (const std::size_t at : *mask_cells) {
            if (trial_ptr[at] != unowned) continue;
            const std::size_t urow = at / ucols;
            const std::int64_t row = static_cast<std::int64_t>(urow);
            const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
            if (borrow_cell_ok(grid, survey, tight_rail, trial_ptr, tight, donor_ptr, single_donor, pinned_ptr, claim_free, col, row, at))
                gained.push_back(at);
        }
    } else {
        for (std::int64_t r = 0; r < rows; ++r) {
            const std::size_t off = static_cast<std::size_t>(r) * ucols;
            for (std::int64_t c = 0; c < cols; ++c) {
                const std::size_t at = off + static_cast<std::size_t>(c);
                if (trial_ptr[at] != unowned) continue;
                if (borrow_cell_ok(grid, survey, tight_rail, trial_ptr, tight, donor_ptr, single_donor, pinned_ptr, claim_free, c, r, at))
                    gained.push_back(at);
            }
        }
    }
    if (gained.empty()) return false;
    for (const std::size_t at : gained) trial[at] = tight;
    for (const std::size_t at : gained)
        grid_around(grid, at, [&](std::size_t near) {
            const int who = trial[near];
            if (single_donor >= 0 ? (who == single_donor) : (who >= 0 && donor_ptr[who] != 0)) trial[near] = unowned;
        });
    return true;
}

void build_local_mask_cells(const Grid& grid, std::size_t cells, const std::vector<std::size_t>& focus,
                            std::int64_t radius, std::vector<std::size_t>& out_cells) {
    thread_local std::vector<std::uint32_t> stamp;
    thread_local std::uint32_t epoch = 0;
    if (stamp.size() != cells) {
        stamp.assign(cells, 0);
        epoch = 0;
    }
    if (++epoch == 0) {
        std::fill(stamp.begin(), stamp.end(), std::uint32_t{0});
        epoch = 1;
    }
    out_cells.clear();
    std::uint32_t* stamp_ptr = stamp.data();
    for (const std::size_t at : focus)
        grid_within(grid, at, radius, [&](std::size_t near) {
            if (stamp_ptr[near] != epoch) {
                stamp_ptr[near] = epoch;
                out_cells.push_back(near);
            }
        });
}

bool relief_spared(const PowerPlan& base_plan, const PowerPlan& judged, int tight) {
    for (std::size_t index = 0; index < base_plan.rails.size(); ++index)
        if (static_cast<int>(index) != tight &&
            judged.rails[index].needed - judged.rails[index].corridor > base_plan.rails[index].needed - base_plan.rails[index].corridor)
            return false;
    return true;
}

int find_tight_rail(const PowerPlan& plan, Nm& worst) {
    int tight = unowned;
    worst = 0;
    for (std::size_t index = 0; index < plan.rails.size(); ++index)
        if (plan.rails[index].needed - plan.rails[index].corridor > worst) {
            worst = plan.rails[index].needed - plan.rails[index].corridor;
            tight = static_cast<int>(index);
        }
    return tight;
}

template <typename Cache>
struct ReliefBest {
    int into = unowned;
    PowerPlan plan;
    std::vector<int> owner;
    std::vector<std::vector<std::size_t>> necks;
    Cache cache;
};

template <typename Cache>
void commit_relief_best(ReliefBest<Cache>& best, const std::vector<Rail>& rails, std::size_t target_idx,
                        std::vector<int>& owner, PowerPlan& plan, std::vector<std::vector<std::size_t>>& necks,
                        Cache& cache, std::vector<std::pair<int, int>>& pushes) {
    pushes.emplace_back(rails[target_idx].net, rails[static_cast<std::size_t>(best.into)].net);
    owner = std::move(best.owner);
    plan = std::move(best.plan);
    necks = std::move(best.necks);
    cache = std::move(best.cache);
}

struct ReliefDonors {
    std::vector<std::size_t> focus;
    std::vector<int> beside;
    std::vector<int> local_beside;
    std::int64_t local_radius = 0;
};

ReliefDonors collect_donor_candidates(const Grid& grid, const LayerSurvey& survey,
                                      const std::vector<Rail>& rails, const std::vector<int>& owner,
                                      const PowerPlan& plan, const std::vector<std::vector<std::size_t>>& necks,
                                      int tight, Nm worst, std::int64_t probe_cells, Nm shy_limit) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    ReliefDonors out;
    out.focus = necks[tight_idx];
    if (out.focus.empty()) {
        const Point weak = plan.rails[tight_idx].weakest;
        const std::int64_t wc = (weak.x - grid.origin.x) / grid.cell, wr = (weak.y - grid.origin.y) / grid.cell;
        if (grid.inside(wc, wr)) out.focus.push_back(grid.index(wc, wr));
    }
    for (const std::size_t at : out.focus)
        grid_within(grid, at, probe_cells, [&](std::size_t near) {
            if (owner[near] != unowned && owner[near] != tight) push_unique_rail(out.beside, owner[near]);
        });
    if (out.beside.empty()) {
        const std::int64_t cols = grid.columns, rows = grid.rows;
        const std::size_t ucols = static_cast<std::size_t>(cols);
        const int* owner_ptr = owner.data();
        const Rail& tight_rail = rails[tight_idx];
        std::vector<char> seen_beside(rails.size(), 0);
        for (std::int64_t r = 0; r < rows; ++r) {
            const std::size_t off = static_cast<std::size_t>(r) * ucols;
            const std::int64_t r0 = r > 0 ? r - 1 : 0;
            const std::int64_t r1 = r + 1 < rows ? r + 1 : rows - 1;
            for (std::int64_t c = 0; c < cols; ++c) {
                const std::size_t at = off + static_cast<std::size_t>(c);
                if (owner_ptr[at] != unowned || survey.shut[at] || tight_rail.sensed[at]) continue;
                const std::int64_t c0 = c > 0 ? c - 1 : 0;
                const std::int64_t c1 = c + 1 < cols ? c + 1 : cols - 1;
                bool mine = false;
                for (std::int64_t nr = r0; nr <= r1 && !mine; ++nr) {
                    const int* nr_ptr = owner_ptr + static_cast<std::size_t>(nr) * ucols;
                    for (std::int64_t nc = c0; nc <= c1; ++nc)
                        if (nr_ptr[nc] == tight) {
                            mine = true;
                            break;
                        }
                }
                if (!mine || !foreign_allows(survey, tight_rail.net, at)) continue;
                for (std::int64_t nr = r0; nr <= r1; ++nr) {
                    const int* nr_ptr = owner_ptr + static_cast<std::size_t>(nr) * ucols;
                    for (std::int64_t nc = c0; nc <= c1; ++nc) {
                        const int who = nr_ptr[nc];
                        if (who != unowned && who != tight && !seen_beside[static_cast<std::size_t>(who)]) {
                            seen_beside[static_cast<std::size_t>(who)] = 1;
                            out.beside.push_back(who);
                        }
                    }
                }
            }
        }
    }
    const std::int64_t needed_cells = (plan.rails[tight_idx].needed + grid.cell - 1) / grid.cell;
    out.local_radius = std::max<std::int64_t>(2 * probe_cells, needed_cells);
    std::vector<char> seen_local(rails.size(), 0);
    for (const std::size_t at : out.focus)
        grid_within(grid, at, out.local_radius, [&](std::size_t near) {
            const int who = owner[near];
            if (who != unowned && who != tight && !seen_local[static_cast<std::size_t>(who)]) {
                seen_local[static_cast<std::size_t>(who)] = 1;
                out.local_beside.push_back(who);
            }
        });
    const auto by_donor_rank = [&](int a, int b) {
        if (rails[static_cast<std::size_t>(a)].trunk != rails[static_cast<std::size_t>(b)].trunk)
            return rails[static_cast<std::size_t>(a)].trunk < rails[static_cast<std::size_t>(b)].trunk;
        return a < b;
    };
    std::stable_sort(out.beside.begin(), out.beside.end(), by_donor_rank);
    std::stable_sort(out.local_beside.begin(), out.local_beside.end(), by_donor_rank);
    if (worst >= shy_limit && out.local_beside.size() > 2) out.local_beside.resize(2);
    return out;
}

template <typename Cache>
bool only_zero_donor_unseated(std::size_t cells, const std::vector<Rail>& rails, const PowerPlan& base_plan,
                              const Cache& base_cache, const PowerPlan& judged, const Cache& trial_cache, int tight) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    if (judged.rails[tight_idx].joined < base_plan.rails[tight_idx].joined) return false;
    if (trial_cache.settled_owner.size() != cells || base_cache.settled_owner.size() != cells) return false;
    for (std::size_t index = 0; index < rails.size(); ++index) {
        if (base_plan.rails[index].joined > 0 && judged.rails[index].joined == 0) return false;
        const int self = static_cast<int>(index);
        for (const Seat& seat : rails[index].seats) {
            if (seat.senses || !seat.seated) continue;
            if (base_cache.settled_owner[seat.cell] == self && trial_cache.settled_owner[seat.cell] != self) {
                if (self == tight || std::abs(seat.amps) > 0.0) return false;
            }
        }
    }
    return true;
}

template <typename Cache, typename SettleFn, typename SpentFn>
void try_local_donors(const Grid& grid, std::size_t cells, const LayerSurvey& survey, const std::vector<Rail>& rails,
                      const std::vector<int>& owner, const PowerPlan& base_plan,
                      const std::vector<std::vector<std::size_t>>& base_necks, const Cache& base_cache,
                      const std::vector<std::size_t>& mask_cells, int tight, const std::vector<int>& donors,
                      const std::vector<int>& pinned, bool allow_zero_unseat, int label_donor,
                      std::size_t eff_local_depth, std::size_t base_seated, std::size_t nonzero_seated,
                      Nm tight_before, SettleFn&& settle_fn, SpentFn&& spent_fn, ReliefBest<Cache>& best,
                      bool* broke_spared = nullptr) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    std::vector<int> trial = owner;
    for (std::size_t step = 0; step < eff_local_depth; ++step) {
        if (spent_fn()) break;
        if (!borrow_step(grid, survey, rails, trial, tight, donors, &mask_cells, pinned, true)) break;
        std::vector<std::vector<std::size_t>> trial_necks;
        Cache trial_cache;
        bool screened = false;
        const std::size_t floor_count = allow_zero_unseat ? nonzero_seated : base_seated;
        PowerPlan judged = settle_fn(trial, trial_necks, floor_count, false, &screened, &base_plan, &base_necks, &base_cache, &trial_cache);
        if (screened) break;
        if (!relief_spared(base_plan, judged, tight)) {
            if (step == 0 && broke_spared != nullptr) *broke_spared = true;
            break;
        }
        if (allow_zero_unseat ? !only_zero_donor_unseated(cells, rails, base_plan, base_cache, judged, trial_cache, tight)
                              : seated_count(judged) < base_seated)
            break;
        const Nm tight_after = judged.rails[tight_idx].needed - judged.rails[tight_idx].corridor;
        if (tight_after < tight_before && lacking_copper(judged) < lacking_copper(best.into == unowned ? base_plan : best.plan)) {
            best.into = label_donor;
            best.plan = std::move(judged);
            best.owner = trial;
            best.necks = std::move(trial_necks);
            best.cache = std::move(trial_cache);
            if (best.plan.rails[tight_idx].needed == 0) break;
        }
    }
}

template <typename Cache, typename SettleFn, typename SpentFn>
void try_local_donor_pass(const Grid& grid, std::size_t cells, const LayerSurvey& survey, const std::vector<Rail>& rails,
                          const std::vector<int>& owner, const PowerPlan& base_plan,
                          const std::vector<std::vector<std::size_t>>& base_necks, const Cache& base_cache,
                          const std::vector<std::size_t>& mask_cells, int tight, const std::vector<int>& local_beside,
                          const std::vector<int>& pinned, bool allow_zero_unseat, std::size_t eff_local_depth,
                          std::size_t base_seated, std::size_t nonzero_seated, Nm tight_before,
                          SettleFn&& settle_fn, SpentFn&& spent_fn, ReliefBest<Cache>& best) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    std::vector<int> multi_donors;
    for (const int other : local_beside) {
        if (spent_fn()) break;
        bool broke_spared = false;
        try_local_donors(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, mask_cells, tight,
                         {other}, pinned, allow_zero_unseat, other, eff_local_depth, base_seated, nonzero_seated,
                         tight_before, settle_fn, spent_fn, best, &broke_spared);
        if (!broke_spared) multi_donors.push_back(other);
        if (best.into != unowned && best.plan.rails[tight_idx].needed == 0) break;
    }
    if (best.into == unowned && multi_donors.size() >= 2) {
        try_local_donors(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, mask_cells, tight,
                         multi_donors, pinned, allow_zero_unseat, multi_donors.front(), eff_local_depth, base_seated,
                         nonzero_seated, tight_before, settle_fn, spent_fn, best);
    }
}

template <typename Cache, typename SettleFn, typename SpentFn>
void try_local_relief_radius(const Grid& grid, std::size_t cells, const LayerSurvey& survey, const std::vector<Rail>& rails,
                             const std::vector<int>& owner, const PowerPlan& base_plan,
                             const std::vector<std::vector<std::size_t>>& base_necks, const Cache& base_cache,
                             const ReliefDonors& donors, const std::vector<int>& pinned_seat,
                             const std::vector<int>& pinned_nonzero_seat, int tight, Nm worst, Nm pinch_limit,
                             Nm shy_limit, std::size_t eff_local_depth, std::size_t base_seated,
                             std::int64_t radius, SettleFn&& settle_fn, SpentFn&& spent_fn, ReliefBest<Cache>& best) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    if (donors.focus.empty() || donors.local_beside.empty() || eff_local_depth == 0 ||
        base_plan.rails[tight_idx].corridor <= 0 || worst > pinch_limit)
        return;
    std::vector<std::size_t> mask_cells;
    build_local_mask_cells(grid, cells, donors.focus, radius, mask_cells);
    const Nm tight_before = base_plan.rails[tight_idx].needed - base_plan.rails[tight_idx].corridor;
    std::size_t nonzero_seated = 0;
    for (std::size_t index = 0; index < rails.size(); ++index)
        for (const Seat& seat : rails[index].seats)
            if (!seat.senses && seat.seated && base_cache.settled_owner[seat.cell] == static_cast<int>(index) && std::abs(seat.amps) > 0.0)
                ++nonzero_seated;
    try_local_donor_pass(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, mask_cells, tight,
                         donors.local_beside, pinned_seat, false, eff_local_depth, base_seated, nonzero_seated,
                         tight_before, settle_fn, spent_fn, best);
    if (best.into == unowned && worst < shy_limit) {
        try_local_donor_pass(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, mask_cells, tight,
                             donors.local_beside, pinned_nonzero_seat, true, eff_local_depth, base_seated, nonzero_seated,
                             tight_before, settle_fn, spent_fn, best);
    }
}

template <typename Cache, typename SettleFn, typename SpentFn>
void try_local_relief_radii(const Grid& grid, std::size_t cells, const LayerSurvey& survey, const std::vector<Rail>& rails,
                            const std::vector<int>& owner, const PowerPlan& base_plan,
                            const std::vector<std::vector<std::size_t>>& base_necks, const Cache& base_cache,
                            const ReliefDonors& donors, const std::vector<int>& pinned_seat,
                            const std::vector<int>& pinned_nonzero_seat, int tight, Nm worst, Nm pinch_limit,
                            Nm shy_limit, std::size_t eff_local_depth, std::size_t base_seated,
                            std::int64_t probe_cells, SettleFn&& settle_fn, SpentFn&& spent_fn, ReliefBest<Cache>& best) {
    if (probe_cells < donors.local_radius) {
        try_local_relief_radius(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, donors,
                                pinned_seat, pinned_nonzero_seat, tight, worst, pinch_limit, shy_limit,
                                eff_local_depth, base_seated, probe_cells, settle_fn, spent_fn, best);
    }
    if (best.into == unowned) {
        try_local_relief_radius(grid, cells, survey, rails, owner, base_plan, base_necks, base_cache, donors,
                                pinned_seat, pinned_nonzero_seat, tight, worst, pinch_limit, shy_limit,
                                eff_local_depth, base_seated, donors.local_radius, settle_fn, spent_fn, best);
    }
}

template <typename Cache, typename SettleFn, typename SpentFn>
void try_boundary_relief(const Grid& grid, const LayerSurvey& survey, const std::vector<Rail>& rails,
                         const std::vector<int>& owner, const PowerPlan& base_plan,
                         const std::vector<std::vector<std::size_t>>& base_necks, const Cache& base_cache,
                         const std::vector<int>& beside, const std::vector<int>& pinned_seat, int tight,
                         std::size_t base_seated, SettleFn&& settle_fn, SpentFn&& spent_fn, ReliefBest<Cache>& best) {
    const std::size_t tight_idx = static_cast<std::size_t>(tight);
    for (const int other : beside) {
        if (spent_fn()) break;
        std::vector<int> trial = owner;
        if (!borrow_step(grid, survey, rails, trial, tight, {other}, nullptr, pinned_seat)) continue;
        std::vector<std::vector<std::size_t>> trial_necks;
        Cache trial_cache;
        bool screened = false;
        PowerPlan judged = settle_fn(trial, trial_necks, base_seated, false, &screened, &base_plan, &base_necks, &base_cache, &trial_cache);
        if (screened) continue;
        if (!relief_spared(base_plan, judged, tight) || seated_count(judged) < base_seated ||
            lacking_copper(judged) >= lacking_copper(best.into == unowned ? base_plan : best.plan))
            continue;
        best.into = other;
        best.plan = std::move(judged);
        best.owner = std::move(trial);
        best.necks = std::move(trial_necks);
        best.cache = std::move(trial_cache);
        if (best.plan.rails[tight_idx].needed == 0) break;
    }
}

std::vector<std::vector<std::size_t>> collect_stranded_gained(const Grid& grid, const LayerSurvey& survey,
                                                              const Rail& rail, std::size_t rail_count,
                                                              const std::vector<int>& owner, int target) {
    std::vector<std::vector<std::size_t>> by_donor(rail_count);
    const std::int64_t cols = grid.columns, rows = grid.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const int* owner_ptr = owner.data();
    const char* shut = survey.shut.data();
    const char* sensed = rail.sensed.data();
    for (std::int64_t r = 0; r < rows; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        const std::int64_t r0 = r > 0 ? r - 1 : 0;
        const std::int64_t r1 = r + 1 < rows ? r + 1 : rows - 1;
        for (std::int64_t c = 0; c < cols; ++c) {
            const std::size_t at = off + static_cast<std::size_t>(c);
            if (owner_ptr[at] != unowned || shut[at] || sensed[at]) continue;
            const std::int64_t c0 = c > 0 ? c - 1 : 0;
            const std::int64_t c1 = c + 1 < cols ? c + 1 : cols - 1;
            bool mine = false, third = false;
            int neighbor = unowned;
            for (std::int64_t nr = r0; nr <= r1 && !third; ++nr) {
                const int* nr_ptr = owner_ptr + static_cast<std::size_t>(nr) * ucols;
                for (std::int64_t nc = c0; nc <= c1; ++nc) {
                    const int who = nr_ptr[nc];
                    if (who == unowned) continue;
                    if (who == target) {
                        mine = true;
                    } else if (neighbor == unowned || neighbor == who) {
                        neighbor = who;
                    } else {
                        third = true;
                        break;
                    }
                }
            }
            if (mine && neighbor != unowned && !third && foreign_allows(survey, rail.net, at))
                by_donor[static_cast<std::size_t>(neighbor)].push_back(at);
        }
    }
    return by_donor;
}

template <typename Cache, typename SettleFn, typename SpentFn>
bool try_stranded_relief(const Grid& grid, const LayerSurvey& survey, const std::vector<Rail>& rails,
                         std::vector<int>& owner, PowerPlan& plan, std::vector<std::vector<std::size_t>>& necks,
                         Cache& cache, std::vector<std::pair<int, int>>& pushes, SettleFn&& settle_fn, SpentFn&& spent_fn) {
    std::vector<std::size_t> stranded_rails;
    for (std::size_t index = 0; index < plan.rails.size(); ++index)
        if (!plan.rails[index].stranded.empty()) stranded_rails.push_back(index);
    if (stranded_rails.empty()) return false;
    std::stable_sort(stranded_rails.begin(), stranded_rails.end(), [&](std::size_t a, std::size_t b) {
        return plan.rails[a].stranded.size() > plan.rails[b].stranded.size();
    });
    for (const std::size_t candidate : stranded_rails) {
        if (spent_fn()) break;
        const int target = static_cast<int>(candidate);
        const auto by_donor = collect_stranded_gained(grid, survey, rails[candidate], rails.size(), owner, target);
        ReliefBest<Cache> best;
        for (std::size_t donor_idx = 0; donor_idx < by_donor.size(); ++donor_idx) {
            const std::vector<std::size_t>& gained = by_donor[donor_idx];
            if (gained.empty()) continue;
            if (spent_fn()) break;
            const int other = static_cast<int>(donor_idx);
            std::vector<int> trial = owner;
            for (const std::size_t at : gained) trial[at] = target;
            for (const std::size_t at : gained)
                grid_around(grid, at, [&](std::size_t near) {
                    if (trial[near] == other) trial[near] = unowned;
                });
            std::vector<std::vector<std::size_t>> trial_necks;
            Cache trial_cache;
            bool screened = false;
            const std::size_t cur_seated = seated_count(best.into == unowned ? plan : best.plan);
            PowerPlan judged = settle_fn(trial, trial_necks, cur_seated, true, &screened, &plan, &necks, &cache, &trial_cache);
            if (screened || lacking_copper(judged) != 0 || seated_count(judged) <= cur_seated) continue;
            best.into = other;
            best.plan = std::move(judged);
            best.owner = std::move(trial);
            best.necks = std::move(trial_necks);
            best.cache = std::move(trial_cache);
        }
        if (best.into == unowned) continue;
        commit_relief_best(best, rails, candidate, owner, plan, necks, cache, pushes);
        return true;
    }
    return false;
}

}

PowerPlan Planner::spread() {
    std::vector<int> owner = flood_initial_owner(grid_, cells_, *survey_, rails_);
    std::vector<std::vector<std::size_t>> necks;
    JudgeCache cache;
    PowerPlan plan = settle(owner, necks, std::nullopt, false, nullptr, nullptr, nullptr, nullptr, &cache);
    std::vector<int> pinned_seat(cells_, unowned), pinned_nonzero_seat(cells_, unowned);
    for (std::size_t index = 0; index < rails_.size(); ++index)
        for (const Seat& seat : rails_[index].seats)
            if (seat.seated) {
                pinned_seat[seat.cell] = static_cast<int>(index);
                if (std::abs(seat.amps) > 0.0) pinned_nonzero_seat[seat.cell] = static_cast<int>(index);
            }
    const auto settle_fn = [&](std::vector<int> trial, std::vector<std::vector<std::size_t>>& trial_necks,
                               std::optional<std::size_t> floor, bool strict, bool* screened,
                               const PowerPlan* base_plan, const std::vector<std::vector<std::size_t>>* base_necks,
                               const JudgeCache* base_cache, JudgeCache* cache_out) {
        return settle(std::move(trial), trial_necks, floor, strict, screened, base_plan, base_necks, base_cache, cache_out);
    };
    std::vector<std::pair<int, int>> pushes;
    const std::size_t relief_rounds = variant_.relief ? static_cast<std::size_t>(constants::power_relief.value) : 0;
    const std::int64_t probe_cells = static_cast<std::int64_t>(constants::relief_probe_cells.value);
    const std::size_t local_depth = static_cast<std::size_t>(constants::relief_local_depth.value);
    const std::size_t drop_budget = static_cast<std::size_t>(constants::relief_drop_budget.value);
    const Nm shy_limit = static_cast<Nm>(relief_shy_pinch_limit.value);
    const std::size_t shy_extra = variant_.relief ? static_cast<std::size_t>(relief_shy_extra_depth.value) : 0;
    const Nm pinch_limit = 2 * probe_cells * grid_.cell;
    for (std::size_t round = 0; round < relief_rounds + shy_extra; ++round) {
        const std::size_t round_start = drop_misses_;
        const auto spent = [&]() { return drop_misses_ - round_start >= drop_budget; };
        Nm worst = 0;
        const int tight = find_tight_rail(plan, worst);
        if (round >= relief_rounds && (tight == unowned || worst >= shy_limit)) break;
        if (tight != unowned) {
            const std::size_t tight_idx = static_cast<std::size_t>(tight);
            const ReliefDonors donors = collect_donor_candidates(grid_, *survey_, rails_, owner, plan, necks, tight, worst, probe_cells, shy_limit);
            const std::size_t eff_local_depth = worst < shy_limit ? local_depth + shy_extra + 1 : local_depth;
            const std::size_t base_seated = seated_count(plan);
            ReliefBest<JudgeCache> best;
            const bool try_local_first = worst < shy_limit && !donors.focus.empty() && !donors.local_beside.empty();
            if (try_local_first)
                try_local_relief_radii(grid_, cells_, *survey_, rails_, owner, plan, necks, cache, donors, pinned_seat,
                                       pinned_nonzero_seat, tight, worst, pinch_limit, shy_limit, eff_local_depth,
                                       base_seated, probe_cells, settle_fn, spent, best);
            if (best.into == unowned)
                try_boundary_relief(grid_, *survey_, rails_, owner, plan, necks, cache, donors.beside,
                                    pinned_seat, tight, base_seated, settle_fn, spent, best);
            if (!try_local_first && best.into == unowned)
                try_local_relief_radii(grid_, cells_, *survey_, rails_, owner, plan, necks, cache, donors, pinned_seat,
                                       pinned_nonzero_seat, tight, worst, pinch_limit, shy_limit, eff_local_depth,
                                       base_seated, probe_cells, settle_fn, spent, best);
            if (best.into == unowned) break;
            commit_relief_best(best, rails_, tight_idx, owner, plan, necks, cache, pushes);
            continue;
        }
        if (!try_stranded_relief(grid_, *survey_, rails_, owner, plan, necks, cache, pushes, settle_fn, spent)) break;
    }
    plan.pushes = std::move(pushes);
    return plan;
}

}
}
