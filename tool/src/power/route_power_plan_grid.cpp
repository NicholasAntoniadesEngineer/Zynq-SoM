#include "route_power_plan_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <vector>

namespace schgen::route::power_detail {
namespace {

constexpr NamedConstant heavy_rail_decap_amps{"heavy_rail_decap_amps", 1.0, "A", "policy",
    "minimum rail current above which decoupling capacitor and protection diode pads receive elevated seating priority on power planes"};
[[maybe_unused]] constexpr std::array route_power_plan_grid_local_registry{heavy_rail_decap_amps};

enum SeatTier { plain_seat, decap_seat, multi_draw_seat, sole_draw_seat, multi_feed_seat, sole_feed_seat };

bool is_decap_or_tvs_pad(const std::string& owner) {
    return owner.size() >= 2 && (owner[0] == 'C' || owner[0] == 'D') &&
           std::isdigit(static_cast<unsigned char>(owner[1])) != 0;
}

void mark_sensed_pad(const Grid& grid, Nm clear, const Item& item, Rail& rail) {
    const Box bound = item.shape.bound();
    const std::int64_t r0 = std::max<std::int64_t>(0, (bound.y0 - clear - grid.origin.y) / grid.cell);
    const std::int64_t r1 = std::min<std::int64_t>(grid.rows - 1, (bound.y1 + clear - grid.origin.y) / grid.cell);
    const std::int64_t c0 = std::max<std::int64_t>(0, (bound.x0 - clear - grid.origin.x) / grid.cell);
    const std::int64_t c1 = std::min<std::int64_t>(grid.columns - 1, (bound.x1 + clear - grid.origin.x) / grid.cell);
    if (r0 > r1 || c0 > c1) return;
    const std::size_t span = static_cast<std::size_t>(c1 - c0 + 1);
    const std::size_t cols = static_cast<std::size_t>(grid.columns);
    char* sensed = rail.sensed.data();
    for (std::int64_t row = r0; row <= r1; ++row)
        std::fill_n(sensed + static_cast<std::size_t>(row) * cols + static_cast<std::size_t>(c0), span, char{1});
}

std::vector<std::vector<const Item*>> bucket_rail_pads(const Board& board, const Grid& grid, std::size_t cells,
                                                       std::vector<Rail>& rails, std::vector<Nm>& sensed_clear) {
    std::vector<std::size_t> net_to_rail(board.nets.size(), rails.size());
    sensed_clear.assign(rails.size(), 0);
    for (std::size_t index = 0; index < rails.size(); ++index) {
        rails[index].sensed.assign(cells, 0);
        const int net = rails[index].net;
        if (net >= 0 && static_cast<std::size_t>(net) < net_to_rail.size()) {
            net_to_rail[static_cast<std::size_t>(net)] = index;
            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
            sensed_clear[index] = board.rules.vias[entry.via].pad + entry.clearance +
                                  std::max(entry.clearance, static_cast<Nm>(constants::mask_dam_gap.value)) + grid.cell;
        }
    }
    std::vector<std::vector<const Item*>> rail_pads(rails.size());
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net < 0) continue;
        const std::size_t unet = static_cast<std::size_t>(item.net);
        if (unet >= net_to_rail.size()) continue;
        const std::size_t rail_index = net_to_rail[unet];
        if (rail_index < rails.size()) rail_pads[rail_index].push_back(&item);
    }
    return rail_pads;
}

std::vector<PendingSeat> collect_pending_seats(const Board& board, const Grid& grid, std::size_t cells,
                                               const std::map<std::string, std::size_t>& pads_of, std::vector<Rail>& rails) {
    std::vector<Nm> sensed_clear;
    const auto rail_pads = bucket_rail_pads(board, grid, cells, rails, sensed_clear);
    std::vector<PendingSeat> pending;
    std::vector<std::size_t> feed_counts(rails.size(), 0), draw_counts(rails.size(), 0);
    std::vector<double> rail_fed(rails.size(), 0.0), rail_drawn(rails.size(), 0.0);
    const double anchor_floor = constants::feed_anchor_amps.value;
    for (std::size_t index = 0; index < rails.size(); ++index) {
        Rail& rail = rails[index];
        for (const Item* ptr : rail_pads[index]) {
            const Item& item = *ptr;
            const bool is_tap = board.taps.count(item.owner) != 0;
            if (is_tap) mark_sensed_pad(grid, sensed_clear[index], item, rail);
            const Point centre = centre_of(item);
            const std::int64_t column = (centre.x - grid.origin.x) / grid.cell, row = (centre.y - grid.origin.y) / grid.cell;
            const auto stated = board.pin_current.find(item.owner);
            Seat seat{0, item.owner, false, stated == board.pin_current.end() ? 0 : stated->second / static_cast<double>(pads_of.at(item.owner)),
                      is_tap,
                      grid.index(std::clamp<std::int64_t>(column, 0, grid.columns - 1), std::clamp<std::int64_t>(row, 0, grid.rows - 1))};
            const std::size_t seat_index = rail.seats.size();
            if (!seat.senses) {
                if (seat.amps > 0.0) rail_fed[index] += seat.amps;
                else if (seat.amps < 0.0) rail_drawn[index] += -seat.amps;
                if (seat.amps >= anchor_floor) ++feed_counts[index];
                else if (-seat.amps >= anchor_floor) ++draw_counts[index];
                pending.push_back({index, seat_index, column, row, plain_seat, std::abs(seat.amps)});
            }
            rail.seats.push_back(std::move(seat));
        }
    }
    const double decap_floor = heavy_rail_decap_amps.value;
    for (PendingSeat& entry : pending) {
        const Seat& seat = rails[entry.rail_index].seats[entry.seat_index];
        const double rail_amps = std::max(rail_fed[entry.rail_index], rail_drawn[entry.rail_index]);
        if (seat.amps >= anchor_floor) entry.tier = feed_counts[entry.rail_index] == 1 ? sole_feed_seat : multi_feed_seat;
        else if (-seat.amps >= anchor_floor) entry.tier = draw_counts[entry.rail_index] == 1 ? sole_draw_seat : multi_draw_seat;
        else if (rail_amps >= decap_floor && is_decap_or_tvs_pad(seat.owner)) {
            entry.tier = decap_seat;
            entry.magnitude = rail_amps;
        }
    }
    std::stable_sort(pending.begin(), pending.end(), [](const PendingSeat& a, const PendingSeat& b) {
        const int a_group = a.tier >= multi_draw_seat ? 2 : (a.tier == decap_seat ? 1 : 0);
        const int b_group = b.tier >= multi_draw_seat ? 2 : (b.tier == decap_seat ? 1 : 0);
        if (a_group != b_group) return a_group > b_group;
        if (a_group > 0 && a.magnitude != b.magnitude) return a.magnitude > b.magnitude;
        if (a_group > 0 && a.tier != b.tier) return a.tier > b.tier;
        return false;
    });
    return pending;
}

bool seat_neighbourhood_clear(const Grid& grid, const std::vector<int>& seat_of,
                              std::int64_t col, std::int64_t row, int self) {
    const std::int64_t r0 = row > 0 ? row - 1 : 0;
    const std::int64_t r1 = row + 1 < grid.rows ? row + 1 : grid.rows - 1;
    const std::int64_t c0 = col > 0 ? col - 1 : 0;
    const std::int64_t c1 = col + 1 < grid.columns ? col + 1 : grid.columns - 1;
    const std::size_t cols = static_cast<std::size_t>(grid.columns);
    const int* seats = seat_of.data();
    for (std::int64_t r = r0; r <= r1; ++r) {
        const int* row_ptr = seats + static_cast<std::size_t>(r) * cols;
        for (std::int64_t c = c0; c <= c1; ++c)
            if (row_ptr[c] != unowned && row_ptr[c] != self) return false;
    }
    return true;
}

void place_pending_seats(const Grid& grid, const LayerSurvey& survey, const std::vector<PendingSeat>& pending,
                         std::vector<Rail>& rails, std::vector<int>& seat_of) {
    const std::int64_t seek_limit = static_cast<std::int64_t>(constants::power_seek.value);
    for (const PendingSeat& entry : pending) {
        Rail& rail = rails[entry.rail_index];
        Seat& seat = rail.seats[entry.seat_index];
        const int self = static_cast<int>(entry.rail_index);
        for (std::int64_t ring = 0; ring <= seek_limit && !seat.seated; ++ring) {
            for (std::int64_t down = -ring; down <= ring && !seat.seated; ++down) {
                const std::int64_t row = entry.row + down;
                if (row < 0 || row >= grid.rows) continue;
                const std::int64_t step = (down == -ring || down == ring || ring == 0) ? 1 : (2 * ring);
                for (std::int64_t across = -ring; across <= ring && !seat.seated; across += step) {
                    const std::int64_t col = entry.column + across;
                    if (col < 0 || col >= grid.columns) continue;
                    const std::size_t at = grid.index(col, row);
                    if (!is_bare_cell(survey, rail, at) || !seat_neighbourhood_clear(grid, seat_of, col, row, self))
                        continue;
                    seat.cell = at;
                    seat.seated = true;
                }
            }
        }
        if (seat.seated) seat_of[seat.cell] = self;
    }
}

struct SeatBlock {
    std::int64_t col = 0;
    std::int64_t row = 0;
    int owner = unowned;
};

void fill_bare_open(const LayerSurvey& survey, const Rail& rail, std::size_t cells, char* open) {
    const char* shut = survey.shut.data();
    const char* sensed = rail.sensed.data();
    const auto* foreign = survey.foreign.data();
    const int net = rail.net;
    for (std::size_t at = 0; at < cells; ++at) {
        if (shut[at] || sensed[at]) {
            open[at] = 0;
            continue;
        }
        const auto& others = foreign[at];
        if (others.empty()) {
            open[at] = 1;
            continue;
        }
        char ok = 1;
        for (const int other : others) {
            if (other != net) {
                ok = 0;
                break;
            }
        }
        open[at] = ok;
    }
}

template <typename Passable>
std::vector<int> rail_groups_of(const Grid& grid, std::size_t cells, const Rail& rail, Passable passable,
                                std::vector<std::size_t>& held) {
    std::vector<int> group(cells, unowned);
    thread_local std::vector<std::size_t> queue;
    const std::int64_t cols = grid.columns, rows = grid.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    int* grp = group.data();
    for (const Seat& from : rail.seats) {
        if (!from.seated || grp[from.cell] != unowned || !passable(from.cell)) continue;
        const int id = static_cast<int>(held.size());
        held.push_back(0);
        queue.clear();
        queue.push_back(from.cell);
        grp[from.cell] = id;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const std::size_t at = queue[head];
            const std::size_t urow = at / ucols;
            const std::int64_t row = static_cast<std::int64_t>(urow);
            const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
            if (col + 1 < cols) {
                const std::size_t next = at + 1;
                if (grp[next] == unowned && passable(next)) {
                    grp[next] = id;
                    queue.push_back(next);
                }
            }
            if (row + 1 < rows) {
                const std::size_t next = at + ucols;
                if (grp[next] == unowned && passable(next)) {
                    grp[next] = id;
                    queue.push_back(next);
                }
            }
            if (col > 0) {
                const std::size_t next = at - 1;
                if (grp[next] == unowned && passable(next)) {
                    grp[next] = id;
                    queue.push_back(next);
                }
            }
            if (row > 0) {
                const std::size_t next = at - ucols;
                if (grp[next] == unowned && passable(next)) {
                    grp[next] = id;
                    queue.push_back(next);
                }
            }
        }
    }
    for (const Seat& seat : rail.seats)
        if (seat.seated && grp[seat.cell] != unowned) ++held[static_cast<std::size_t>(grp[seat.cell])];
    return group;
}

void build_firm_sat(std::int64_t rows, std::int64_t cols, const int* __restrict firm,
                    const char* __restrict claimed, std::vector<std::int32_t>& sat) {
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const std::size_t stride = ucols + 1;
    sat.resize(static_cast<std::size_t>(rows + 1) * stride);
    std::fill_n(sat.data(), stride, std::int32_t{0});
    std::int32_t* __restrict dst = sat.data();
    for (std::int64_t r = 0; r < rows; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        const int* __restrict firm_row = firm + off;
        const char* __restrict claimed_row = claimed + off;
        const std::int32_t* __restrict prev = dst + static_cast<std::size_t>(r) * stride;
        std::int32_t* __restrict cur = dst + static_cast<std::size_t>(r + 1) * stride;
        cur[0] = 0;
        std::int32_t row_sum = 0;
        for (std::int64_t c = 0; c < cols; ++c) {
            row_sum += static_cast<std::int32_t>(firm_row[c] - (claimed_row[c] ? 1 : 0));
            cur[c + 1] = prev[c + 1] + row_sum;
        }
    }
}

void own_at_pos(const Grid& grid, Rail& rail, std::vector<int>& claims_vec, std::vector<int>& firm_vec,
                std::int64_t row, std::int64_t col, std::size_t at) {
    const int barred_val = rail.settled ? firm_vec[at] - (rail.claimed[at] ? 1 : 0) : 0;
    if (!rail.open[at] || rail.owned[at] || barred_val > 0) return;
    rail.owned[at] = 1;
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    const std::int64_t r0 = row > 0 ? row - 1 : 0;
    const std::int64_t r1 = row + 1 < grid.rows ? row + 1 : grid.rows - 1;
    const std::int64_t c0 = col > 0 ? col - 1 : 0;
    const std::int64_t c1 = col + 1 < grid.columns ? col + 1 : grid.columns - 1;
    char* __restrict claimed = rail.claimed.data();
    int* __restrict claims = claims_vec.data();
    if (rail.settled) {
        int* __restrict firm = firm_vec.data();
        for (std::int64_t r = r0; r <= r1; ++r) {
            const std::size_t off = static_cast<std::size_t>(r) * ucols;
            for (std::int64_t c = c0; c <= c1; ++c) {
                const std::size_t beside = off + static_cast<std::size_t>(c);
                if (claimed[beside]) continue;
                claimed[beside] = 1;
                ++claims[beside];
                ++firm[beside];
            }
        }
        return;
    }
    for (std::int64_t r = r0; r <= r1; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c) {
            const std::size_t beside = off + static_cast<std::size_t>(c);
            if (claimed[beside]) continue;
            claimed[beside] = 1;
            ++claims[beside];
        }
    }
}

inline void write_cell_flags(std::int64_t clearance, std::int64_t least, std::int64_t trunk,
                             std::uint8_t keep_mask, char& roomy, char& broad, std::uint8_t& flag) {
    const char is_roomy = clearance > least ? 1 : 0;
    const char is_broad = clearance > trunk ? 1 : 0;
    roomy = is_roomy;
    broad = is_broad;
    flag = static_cast<std::uint8_t>((flag & keep_mask) |
                                     (is_roomy ? flag_roomy : std::uint8_t{0}) |
                                     (is_broad ? flag_broad : std::uint8_t{0}));
}

void widen_forward_pass(const char* open, std::int64_t* clearance, std::int64_t rows, std::int64_t cols) {
    const std::size_t ucols = static_cast<std::size_t>(cols);
    for (std::int64_t col = 0; col < cols; ++col) clearance[col] = open[col] ? 1 : 0;
    if (rows == 1) return;
    const std::size_t last_off = static_cast<std::size_t>(rows - 1) * ucols;
    for (std::int64_t col = 0; col < cols; ++col) clearance[last_off + static_cast<std::size_t>(col)] = open[last_off + static_cast<std::size_t>(col)] ? 1 : 0;
    for (std::int64_t row = 1; row + 1 < rows; ++row) {
        const std::size_t row_off = static_cast<std::size_t>(row) * ucols;
        const std::int64_t* prev = clearance + row_off - ucols;
        std::int64_t* cur = clearance + row_off;
        const char* open_row = open + row_off;
        std::int64_t left = open_row[0] ? 1 : 0;
        cur[0] = left;
        if (cols > 1) {
            std::int64_t p0 = prev[0], p1 = prev[1];
            for (std::int64_t col = 1; col + 1 < cols; ++col) {
                const std::int64_t p2 = prev[col + 1];
                const std::int64_t up = std::min(p0, std::min(p1, p2));
                const std::int64_t val = open_row[col] ? (std::min(left, up) + 1) : 0;
                cur[col] = val;
                left = val;
                p0 = p1;
                p1 = p2;
            }
            cur[cols - 1] = open_row[cols - 1] ? 1 : 0;
        }
    }
}

void widen_backward_and_flags(Rail& rail, std::int64_t rows, std::int64_t cols, std::int64_t least) {
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const std::int64_t trunk = rail.trunk;
    const std::uint8_t keep_mask = static_cast<std::uint8_t>(~(flag_roomy | flag_broad));
    std::int64_t* clearance = rail.clearance.data();
    char* roomy = rail.roomy.data();
    char* broad = rail.broad.data();
    std::uint8_t* flags = rail.flags.data();
    const auto emit_row = [&](std::int64_t row) {
        const std::size_t off = static_cast<std::size_t>(row) * ucols;
        for (std::int64_t col = 0; col < cols; ++col) {
            const std::size_t at = off + static_cast<std::size_t>(col);
            write_cell_flags(clearance[at], least, trunk, keep_mask, roomy[at], broad[at], flags[at]);
        }
    };
    emit_row(rows - 1);
    for (std::int64_t row = rows - 2; row >= 1; --row) {
        const std::size_t off = static_cast<std::size_t>(row) * ucols;
        std::int64_t* cur = clearance + off;
        const std::int64_t* next = cur + ucols;
        char* roomy_row = roomy + off;
        char* broad_row = broad + off;
        std::uint8_t* flags_row = flags + off;
        std::int64_t right = cur[cols - 1];
        write_cell_flags(right, least, trunk, keep_mask, roomy_row[cols - 1], broad_row[cols - 1], flags_row[cols - 1]);
        if (cols > 1) {
            std::int64_t n2 = next[cols - 1], n1 = next[cols - 2];
            for (std::int64_t col = cols - 2; col >= 1; --col) {
                const std::int64_t n0 = next[col - 1];
                const std::int64_t down = std::min(n0, std::min(n1, n2));
                const std::int64_t best = std::min(cur[col], std::min(right, down) + 1);
                cur[col] = best;
                right = best;
                n2 = n1;
                n1 = n0;
                write_cell_flags(best, least, trunk, keep_mask, roomy_row[col], broad_row[col], flags_row[col]);
            }
            write_cell_flags(cur[0], least, trunk, keep_mask, roomy_row[0], broad_row[0], flags_row[0]);
        }
    }
    if (rows > 1) emit_row(0);
}

}

Planner::Planner(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant, const PlanRules& rules,
                 const std::map<int, double>& shares)
    : world_(world), board_(world.board()), site_(site), variant_(variant), rules_(rules), shares_(shares), layer_(layer) {
    if (rules.clearance < 0 || rules.least < 0) throw RouteError("route: the clearance and the narrowest copper of the pours a power plan lays cannot be negative");
    const Box limit = plan_limit(board_);
    grid_ = Grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    if (grid_.columns <= 0 || grid_.rows <= 0) throw RouteError("route: the board is smaller than one cell of the power plan");
    cells_ = static_cast<std::size_t>(grid_.columns * grid_.rows);
    keep_ = rules.clearance;
    solid_ = std::max<std::int64_t>(1, (rules.least + std::max<Nm>(0, keep_ - cell) + cell - 1) / cell);
    const Nm fine = static_cast<Nm>(constants::island_cell.value);
    loss_ = 2 * (rules.least / 2 / fine) * fine + 2 * static_cast<Nm>(constants::current_cell.value);
    rails_.resize(nets.size());
    for (std::size_t rail = 0; rail < nets.size(); ++rail) {
        rails_[rail].net = nets[rail];
        rail_of_[nets[rail]] = rail;
    }
    gather();
}

bool Planner::bare(const Rail& rail, std::size_t at) const {
    return is_bare_cell(*survey_, rail, at);
}

void Planner::survey() {
    const auto found = site_.surveys.find(layer_);
    if (found != site_.surveys.end() && found->second && world_.size() == board_.fixed.size() && found->second->origin == grid_.origin && found->second->cell == grid_.cell &&
        found->second->columns == grid_.columns && found->second->rows == grid_.rows && found->second->clearance == keep_) {
        survey_ = found->second.get();
        return;
    }
    local_survey_ = build_layer_survey(world_, layer_, grid_.cell, keep_);
    survey_ = &local_survey_;
}

void Planner::seat() {
    seat_of_.assign(cells_, unowned);
    for (const Item& item : board_.fixed)
        if (item.kind == ItemKind::pad) ++pads_of_[item.owner];
    const std::vector<PendingSeat> pending = collect_pending_seats(board_, grid_, cells_, pads_of_, rails_);
    place_pending_seats(grid_, *survey_, pending, rails_, seat_of_);
}

void Planner::open_up() {
    const std::int64_t cols = grid_.columns, rows = grid_.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    std::vector<SeatBlock> blocks;
    const int* seat_ptr = seat_of_.data();
    for (std::int64_t row = 0; row < rows; ++row) {
        const int* row_ptr = seat_ptr + static_cast<std::size_t>(row) * ucols;
        for (std::int64_t col = 0; col < cols; ++col)
            if (row_ptr[col] != unowned) blocks.push_back({col, row, row_ptr[col]});
    }
    for (std::size_t index = 0; index < rails_.size(); ++index) {
        Rail& rail = rails_[index];
        const int self = static_cast<int>(index);
        rail.open.resize(cells_);
        rail.wanted.assign(cells_, 0);
        rail.flags.assign(cells_, 0);
        rail.wanted_cells.clear();
        fill_bare_open(*survey_, rail, cells_, rail.open.data());
        char* open = rail.open.data();
        for (const SeatBlock& sb : blocks) {
            if (sb.owner == self) continue;
            const std::int64_t r0 = sb.row > 0 ? sb.row - 1 : 0;
            const std::int64_t r1 = sb.row + 1 < rows ? sb.row + 1 : rows - 1;
            const std::int64_t c0 = sb.col > 0 ? sb.col - 1 : 0;
            const std::int64_t c1 = sb.col + 1 < cols ? sb.col + 1 : cols - 1;
            for (std::int64_t r = r0; r <= r1; ++r) {
                char* row_open = open + static_cast<std::size_t>(r) * ucols;
                for (std::int64_t c = c0; c <= c1; ++c) row_open[c] = 0;
            }
        }
        rail.sought = 0;
        rail.draw.assign(cells_, 0);
        double fed = 0;
        for (const Seat& seat : rail.seats)
            if (seat.seated) {
                if (!rail.wanted[seat.cell]) {
                    rail.wanted[seat.cell] = 1;
                    rail.flags[seat.cell] = static_cast<std::uint8_t>(rail.flags[seat.cell] | flag_wanted);
                    rail.wanted_cells.push_back(seat.cell);
                }
                rail.draw[seat.cell] += seat.amps;
                fed += std::max(seat.amps, 0.0);
                ++rail.sought;
            }
        rail.trunk = girth_for(rail.net, fed);
        widen(rail);
    }
}

void Planner::widen(Rail& rail) {
    const std::int64_t cols = grid_.columns, rows = grid_.rows;
    rail.clearance.resize(cells_);
    rail.roomy.resize(cells_);
    rail.broad.resize(cells_);
    widen_forward_pass(rail.open.data(), rail.clearance.data(), rows, cols);
    widen_backward_and_flags(rail, rows, cols, least_);
}

double Planner::share_of(int net) const {
    const auto found = shares_.find(net);
    if (found == shares_.end() || found->second >= 1.0) return 1.0;
    return std::max(0.0, found->second);
}

Nm Planner::needs_of(int net, double amps) const {
    const Nm full = width_for(amps, board_.rules.layers[layer_].copper, inner());
    if (full <= 0) return 0;
    const double share = share_of(net);
    if (share >= 1.0) return full;
    return static_cast<Nm>(std::ceil(static_cast<double>(full) * share));
}

std::int64_t Planner::girth_for(int net, double amps) const {
    const Nm needed = needs_of(net, amps);
    if (needed == 0) return least_;
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    const Nm quantized = needed > 0 ? ((needed + coarse - 1) / coarse) * coarse : 0;
    const Nm target = quantized + loss_;
    return std::max<std::int64_t>(least_, ((target + grid_.cell - 1) / grid_.cell) / 2);
}

std::int64_t Planner::pad_halo_for(int net) const {
    const Nm margin = landing_margin(net) + grid_.cell / 2;
    return std::max<std::int64_t>(least_, (margin + grid_.cell - 1) / grid_.cell);
}

void Planner::gather() {
    if (site_.reach != static_cast<Nm>(constants::power_seek.value) * grid_.cell) throw RouteError("route: the landing places of the power site were found for another cell size than the plan's");
    for (std::size_t index = 0; index < site_.loads.size(); ++index) {
        if (rail_of_.count(site_.loads[index].net) == 0) continue;
        loads_.push_back(site_.loads[index]);
        landings_.push_back(site_.landings[index]);
    }
    for (const auto& entry : rail_of_) {
        const int net = entry.first;
        if (std::none_of(loads_.begin(), loads_.end(), [&](const PourLoad& load) { return load.net == net; }) &&
            std::any_of(board_.fixed.begin(), board_.fixed.end(), [&](const Item& item) { return item.kind == ItemKind::pad && item.net == net; }))
            throw RouteError("route: the power site was found without the rail " + board_.nets[static_cast<std::size_t>(net)].name);
    }
    carrying_ = std::any_of(loads_.begin(), loads_.end(), [](const PourLoad& load) { return load.amps != 0; });
    gap_bound_ = std::max({board_.rules.hole_spacing, static_cast<Nm>(constants::via_foreign_pad_dam.value), static_cast<Nm>(constants::power_via_foreign_pad_dam.value)});
    for (std::size_t first = 0; first < board_.rules.classes.size(); ++first)
        for (std::size_t second = 0; second < board_.rules.classes.size(); ++second) gap_bound_ = std::max(gap_bound_, board_.rules.clearance(first, second));
    for (const Item& item : site_.held) gap_bound_ = std::max(gap_bound_, item.clearance);
}

void Planner::root_in(Rail& rail, const std::vector<int>& group, int widest) {
    bool rooted = false;
    double most = 0;
    for (const Seat& seat : rail.seats) {
        if (!seat.seated || group[seat.cell] != widest || (rooted && seat.amps <= most)) continue;
        rail.root = seat.cell;
        most = seat.amps;
        rooted = true;
    }
}

int Planner::best_group(const Rail& rail, const std::vector<int>& group, const std::vector<std::size_t>& held) const {
    std::vector<double> feed_amps(held.size(), 0.0), draw_amps(held.size(), 0.0);
    const double anchor_floor = constants::feed_anchor_amps.value;
    for (const Seat& seat : rail.seats) {
        if (!seat.seated || group[seat.cell] == unowned) continue;
        const std::size_t id = static_cast<std::size_t>(group[seat.cell]);
        if (seat.amps >= anchor_floor) feed_amps[id] += seat.amps;
        else if (-seat.amps >= anchor_floor) draw_amps[id] += -seat.amps;
    }
    int pick = 0;
    for (std::size_t id = 1; id < held.size(); ++id) {
        const std::size_t cur = static_cast<std::size_t>(pick);
        const bool id_both = feed_amps[id] > 0.0 && draw_amps[id] > 0.0;
        const bool cur_both = feed_amps[cur] > 0.0 && draw_amps[cur] > 0.0;
        if (id_both != cur_both) {
            if (id_both) pick = static_cast<int>(id);
            continue;
        }
        if (held[id] > held[cur]) pick = static_cast<int>(id);
    }
    return pick;
}

void Planner::keep_widest() {
    for (Rail& rail : rails_) {
        std::vector<std::size_t> held;
        const std::uint8_t* flags = rail.flags.data();
        const std::vector<int> group = rail_groups_of(grid_, cells_, rail, [&](std::size_t at) {
            return (flags[at] & (flag_roomy | flag_wanted)) != 0;
        }, held);
        if (held.empty()) continue;
        const int widest = best_group(rail, group, held);
        for (Seat& seat : rail.seats)
            if (seat.seated && group[seat.cell] != widest) {
                seat.seated = false;
                seat_of_[seat.cell] = unowned;
            }
        root_in(rail, group, widest);
    }
}

bool Planner::root_again(Rail& rail) {
    std::vector<std::size_t> held;
    const std::int64_t cols = grid_.columns, rows = grid_.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const std::uint8_t* flags = rail.flags.data();
    thread_local std::vector<std::int32_t> firm_sat;
    const bool use_sat = rail.settled &&
                         static_cast<std::int64_t>(cells_) * static_cast<std::int64_t>(std::max<std::size_t>(1, rails_.size())) <=
                             std::numeric_limits<std::int32_t>::max();
    if (use_sat) build_firm_sat(rows, cols, firm_.data(), rail.claimed.data(), firm_sat);
    const std::size_t stride = ucols + 1;
    const std::int32_t* sat = use_sat ? firm_sat.data() : nullptr;
    const int* firm = firm_.data();
    const char* claimed = rail.claimed.data();
    const std::vector<int> group = rail_groups_of(grid_, cells_, rail, [&](std::size_t at) {
        const std::uint8_t f = flags[at];
        if ((f & flag_wanted) != 0) return barred(rail, at) == 0;
        if ((f & flag_roomy) == 0) return false;
        if (!rail.settled) return true;
        const std::size_t urow = at / ucols;
        const std::int64_t row = static_cast<std::int64_t>(urow);
        const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
        if (sat != nullptr) {
            const std::size_t r0 = static_cast<std::size_t>(row > least_ ? row - least_ : 0);
            const std::size_t r1 = static_cast<std::size_t>(row + least_ + 1 < rows ? row + least_ + 1 : rows);
            const std::size_t c0 = static_cast<std::size_t>(col > least_ ? col - least_ : 0);
            const std::size_t c1 = static_cast<std::size_t>(col + least_ + 1 < cols ? col + least_ + 1 : cols);
            const std::int32_t* row0 = sat + r0 * stride;
            const std::int32_t* row1 = sat + r1 * stride;
            return (row1[c1] - row0[c1]) - (row1[c0] - row0[c0]) == 0;
        }
        const std::int64_t r0 = row > least_ ? row - least_ : 0;
        const std::int64_t r1 = row + least_ < rows ? row + least_ : rows - 1;
        const std::int64_t c0 = col > least_ ? col - least_ : 0;
        const std::int64_t c1 = col + least_ < cols ? col + least_ : cols - 1;
        for (std::int64_t r = r0; r <= r1; ++r) {
            const std::size_t off = static_cast<std::size_t>(r) * ucols;
            for (std::int64_t c = c0; c <= c1; ++c) {
                const std::size_t beside = off + static_cast<std::size_t>(c);
                if (firm[beside] > (claimed[beside] ? 1 : 0)) return false;
            }
        }
        return true;
    }, held);
    if (held.empty()) return false;
    root_in(rail, group, best_group(rail, group, held));
    return true;
}

void Planner::lift(Rail& rail) {
    const std::uint8_t clear_centre = static_cast<std::uint8_t>(~flag_centre);
    if (rail.centre.size() == cells_ && rail.claimed.size() == cells_ && rail.owned.size() == cells_ &&
        rail.girth.size() == cells_ && rail.parent.size() == cells_) {
        char* __restrict claimed = rail.claimed.data();
        char* __restrict owned = rail.owned.data();
        int* __restrict claims = claims_.data();
        if (rail.settled) {
            int* __restrict firm = firm_.data();
            for (std::size_t at = 0; at < cells_; ++at) {
                if (!claimed[at]) continue;
                claimed[at] = 0;
                owned[at] = 0;
                --claims[at];
                --firm[at];
            }
        } else {
            for (std::size_t at = 0; at < cells_; ++at) {
                if (!claimed[at]) continue;
                claimed[at] = 0;
                owned[at] = 0;
                --claims[at];
            }
        }
        for (const std::size_t at : rail.trail) {
            rail.centre[at] = 0;
            rail.flags[at] = static_cast<std::uint8_t>(rail.flags[at] & clear_centre);
            rail.girth[at] = 0;
            rail.parent[at] = 0;
        }
        rail.heaviest = 0;
        rail.trail.clear();
        return;
    }
    if (!rail.claimed.empty()) {
        const char* __restrict claimed = rail.claimed.data();
        int* __restrict claims = claims_.data();
        if (rail.settled) {
            int* __restrict firm = firm_.data();
            for (std::size_t at = 0; at < cells_; ++at) {
                if (!claimed[at]) continue;
                --claims[at];
                --firm[at];
            }
        } else {
            for (std::size_t at = 0; at < cells_; ++at)
                if (claimed[at]) --claims[at];
        }
    }
    rail.centre.assign(cells_, 0);
    for (std::uint8_t& f : rail.flags) f = static_cast<std::uint8_t>(f & clear_centre);
    rail.owned.assign(cells_, 0);
    rail.claimed.assign(cells_, 0);
    rail.heaviest = 0;
    rail.girth.assign(cells_, 0);
    rail.parent.assign(cells_, 0);
    rail.trail.clear();
}

void Planner::own(Rail& rail, std::size_t at) {
    const std::size_t ucols = static_cast<std::size_t>(grid_.columns);
    const std::size_t urow = at / ucols;
    const std::int64_t row = static_cast<std::int64_t>(urow);
    const std::int64_t col = static_cast<std::int64_t>(at - urow * ucols);
    own_at_pos(grid_, rail, claims_, firm_, row, col, at);
}

void Planner::take(Rail& rail, std::size_t centre) {
    rail.centre[centre] = 1;
    rail.flags[centre] = static_cast<std::uint8_t>(rail.flags[centre] | flag_centre);
    const std::size_t ucols = static_cast<std::size_t>(grid_.columns);
    const std::size_t urow = centre / ucols;
    const std::int64_t row = static_cast<std::int64_t>(urow);
    const std::int64_t col = static_cast<std::int64_t>(centre - urow * ucols);
    if (rail.wanted[centre]) {
        own_at_pos(grid_, rail, claims_, firm_, row, col, centre);
        return;
    }
    const std::int64_t r0 = row > least_ ? row - least_ : 0;
    const std::int64_t r1 = row + least_ < grid_.rows ? row + least_ : grid_.rows - 1;
    const std::int64_t c0 = col > least_ ? col - least_ : 0;
    const std::int64_t c1 = col + least_ < grid_.columns ? col + least_ : grid_.columns - 1;
    for (std::int64_t r = r0; r <= r1; ++r) {
        const std::size_t off = static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c) own_at_pos(grid_, rail, claims_, firm_, r, c, off + static_cast<std::size_t>(c));
    }
}

}
