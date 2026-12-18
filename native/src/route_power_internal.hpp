#pragma once

#include "schgen/route_power.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_run.hpp"
#include "schgen/route_search.hpp"

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace schgen::route::power_detail {

inline constexpr int unowned = -1;
inline constexpr std::array<std::int64_t, 4> side_x{1, 0, -1, 0}, side_y{0, 1, 0, -1};
inline constexpr std::uint8_t flag_wanted = 1u;
inline constexpr std::uint8_t flag_roomy = static_cast<std::uint8_t>(std::uint8_t{1} << 1);
inline constexpr std::uint8_t flag_broad = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
inline constexpr std::uint8_t flag_centre = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));

struct Grid {
    Point origin;
    Nm cell = 0;
    std::int64_t columns = 0, rows = 0;
    bool inside(std::int64_t column, std::int64_t row) const { return column >= 0 && row >= 0 && column < columns && row < rows; }
    std::size_t index(std::int64_t column, std::int64_t row) const { return static_cast<std::size_t>(row * columns + column); }
    std::int64_t column_of(std::size_t index) const { return static_cast<std::int64_t>(index) % columns; }
    std::int64_t row_of(std::size_t index) const { return static_cast<std::int64_t>(index) / columns; }
    Point centre(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell + cell / 2, origin.y + row * cell + cell / 2}; }
    Point corner(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell, origin.y + row * cell}; }
};

struct Seat {
    std::size_t cell = 0;
    std::string owner;
    bool seated = false;
    double amps = 0;
    bool senses = false;
    std::size_t pin = 0;
};

Point centre_of(const Item& item);
Nm apart_from(Point at, const Box& box);
Nm spacing(Point one, Point two);
bool inside_outline(const std::vector<Point>& outline, Point at);
std::vector<Point> simplify_path(const std::vector<Point>& raw);
bool within_neck_box(const Box& box, Point at);

template <typename NearOk>
bool build_feeder_segments(const Board& board, const World& world, int net, std::size_t face, const Box& box, Nm width, Nm track_min, Nm step_tol,
                           const std::vector<Point>& path, const std::string& owner_tag, NearOk near_ok,
                           std::vector<Point>& out_path, std::vector<Nm>& out_widths, std::vector<Item>& out_feeders) {
    out_path.clear();
    out_widths.clear();
    out_feeders.clear();
    if (path.size() < 2) return false;
    out_path.push_back(path.front());
    bool stepped = false;
    const auto legal_seg = [&](const Item& seg) {
        return schgen::route::within(seg.shape, board.outline, board.rules.edge_clearance) && world.conflicts(seg).empty() && near_ok(seg);
    };
    const Nm box_w = box.x1 - box.x0, box_h = box.y1 - box.y0;
    const Nm neck_width = std::min(width, std::max(track_min, std::min(box_w, box_h)));
    const double neck_reach = static_cast<double>(constants::neck_reach.value);
    for (std::size_t idx = 0; idx + 1 < path.size(); ++idx) {
        Item seg{ItemKind::track, net, face, face, capsule(path[idx], path[idx + 1], (width + 1) / 2), 0, owner_tag, 0};
        if (legal_seg(seg)) {
            out_feeders.push_back(std::move(seg));
            out_path.push_back(path[idx + 1]);
            out_widths.push_back(width);
            continue;
        }
        if (idx != 0 || neck_width >= width) return false;
        const Point p0 = path[0], p1 = path[1];
        const double seg_len = length_of(p0, p1);
        if (seg_len <= 0.0 || !within_neck_box(box, p0)) return false;
        const auto point_at = [&](double dist) {
            if (dist >= seg_len) return p1;
            const double frac = dist / seg_len;
            Point mid{p0.x + static_cast<Nm>(std::llround(static_cast<double>(p1.x - p0.x) * frac)),
                      p0.y + static_cast<Nm>(std::llround(static_cast<double>(p1.y - p0.y) * frac))};
            if (!within_neck_box(box, mid)) {
                mid = {p0.x + static_cast<Nm>(std::trunc(static_cast<double>(p1.x - p0.x) * frac)),
                       p0.y + static_cast<Nm>(std::trunc(static_cast<double>(p1.y - p0.y) * frac))};
            }
            return mid;
        };
        const auto try_neck = [&](double dist) -> bool {
            const Point mid = point_at(dist);
            if (mid == p0 || !within_neck_box(box, mid)) return false;
            Item neck_seg{ItemKind::track, net, face, face, capsule(p0, mid, (neck_width + 1) / 2), 0, owner_tag, 0};
            if (!legal_seg(neck_seg)) return false;
            if (mid == p1) {
                out_feeders.push_back(std::move(neck_seg));
                out_path.push_back(p1);
                out_widths.push_back(neck_width);
                return true;
            }
            Item tail_seg{ItemKind::track, net, face, face, capsule(mid, p1, (width + 1) / 2), 0, owner_tag, 0};
            if (!legal_seg(tail_seg)) return false;
            out_feeders.push_back(std::move(neck_seg));
            out_feeders.push_back(std::move(tail_seg));
            out_path.push_back(mid);
            out_path.push_back(p1);
            out_widths.push_back(neck_width);
            out_widths.push_back(width);
            return true;
        };
        const double d0 = std::min(seg_len, neck_reach);
        bool ok = try_neck(d0);
        if (!ok && d0 < seg_len) {
            double lo = d0, hi = seg_len;
            const double tol = static_cast<double>(std::max<Nm>(1, step_tol)) / 2.0;
            while (hi - lo > tol) {
                const double mid_d = lo + (hi - lo) / 2.0;
                if (within_neck_box(box, point_at(mid_d))) lo = mid_d;
                else hi = mid_d;
            }
            if (lo > d0) ok = try_neck(lo);
        }
        if (!ok) return false;
        stepped = true;
    }
    if (!stepped) out_widths.clear();
    return true;
}

std::pair<Nm, Nm> octilinear_step(int ux, int uy, Nm pitch);

using Spot = std::pair<Point, Nm>;

struct Rail {
    int net = no_net;
    std::vector<Seat> seats;
    std::vector<char> open, roomy, broad, wanted, centre, owned, claimed, sensed;
    std::vector<std::uint8_t> flags;
    std::vector<std::size_t> wanted_cells;
    std::vector<std::int64_t> clearance;
    std::int64_t trunk = 1;
    std::vector<double> draw;
    std::vector<std::int64_t> girth;
    std::vector<std::size_t> parent, trail;
    std::size_t root = 0, sought = 0;
    double heaviest = 0;
    bool settled = false;
};

Box plan_limit(const Board& board);
std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted, std::int64_t r0 = 0, std::int64_t r1 = -1, std::int64_t c0 = 0, std::int64_t c1 = -1);
bool lands(const World& world, const std::map<int, std::vector<Box>>& surface_pads, const PlanRules& rules, int net, Point at, bool require_dam = true, Nm vip_inset = 0);
LayerSurvey build_layer_survey(const World& world, std::size_t layer, Nm cell, Nm clearance);

struct PictureRecord {
    Point origin{};
    Nm step = 0, columns = 0, rows = 0;
    Nm first_column = 0, last_column = -1, first_row = 0, last_row = -1;
    std::size_t island = 0;
    std::vector<char> copper;
};

struct MeasureRecord {
    Point first{};
    Box window{};
    bool bare = true;
    std::size_t picture = 0;
};

struct DropTrace {
    std::int64_t first_row = 0, last_row = -1, first_column = 0, last_column = -1;
    std::vector<char> mask;
    std::map<std::pair<Nm, Nm>, char> holds;
    std::optional<Box> probes;
    std::vector<PinDrop> nearby;
    std::vector<MeasureRecord> measures;
    std::vector<PictureRecord> pictures;
};

struct DropMemo {
    double amps = 0;
    DropTrace trace;
    std::optional<PinDrop> result;
};

Nm coarse_floor(Nm value, Nm origin, Nm step);
bool same_drop(const PinDrop& one, const PinDrop& two);

struct OppFaceHandoffInput {
    const Board& board;
    const World& world;
    int net = no_net;
    const Item& pad;
    double amps = 0.0;
    Nm needs = 0;
    Nm reach = 0;
    Nm step_cell = 0;
    Nm vip_inset = 0;
    bool tapped = false;
    const std::vector<Item>& near;
    const std::vector<Point>& used_drills;
    const std::function<bool(Point, Nm)>& spot_ok;
    const std::function<bool(Point)>& gang_pour_ok;
    const std::function<bool(Point)>& spread_pour_ok;
    const std::function<Nm(const std::vector<Point>&, Point)>& measure_vias;
    const std::function<std::size_t(const std::vector<Point>&)>& overlap_hits;
    const std::function<void(const Box&)>& note_probe;
};

std::optional<PinDrop> find_opposite_face_drop(const OppFaceHandoffInput& in);

class Planner {
public:
    Planner(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant, const PlanRules& rules,
            const std::map<int, double>& shares = {});

    PowerPlan run();

private:
    template <typename Visit>
    void within(std::size_t at, std::int64_t reach, Visit visit) const {
        const std::int64_t column = grid_.column_of(at), row = grid_.row_of(at);
        for (std::int64_t down = -reach; down <= reach; ++down)
            for (std::int64_t across = -reach; across <= reach; ++across)
                if (grid_.inside(column + across, row + down)) visit(grid_.index(column + across, row + down));
    }

    template <typename Visit>
    void around(std::size_t at, Visit visit) const {
        within(at, 1, visit);
    }

    bool bare(const Rail& rail, std::size_t at) const;
    void survey();
    bool clear_of(const Item& item, const std::vector<Item>& near) const;
    std::vector<char> self_mask(const std::vector<int>& owner, int self, std::int64_t first_row, std::int64_t last_row, std::int64_t first_column, std::int64_t last_column) const;
    static std::vector<char> picture_slice(const IslandPicture& picture, const PictureRecord& record);
    static void note_measure(DropTrace& trace, const Islands& islands, const std::vector<std::size_t>& under, Point first, const Box& window);
    std::vector<PinDrop> nearby_drops(const std::optional<Box>& probes, const std::vector<PinDrop>& chosen) const;
    bool trace_holds(const DropTrace& trace, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                     const std::vector<PinDrop>& chosen) const;
    std::optional<PinDrop> cached_drop_for(std::size_t index, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                                           const std::vector<PinDrop>& chosen, std::deque<Item>& made) const;
    std::optional<PinDrop> drop_for(const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands, const std::vector<PinDrop>& chosen,
                                    std::deque<Item>& made, DropTrace* trace = nullptr) const;
    void seat();
    void open_up();
    void widen(Rail& rail);

    bool inner() const { return layer_ > 0 && layer_ + 1 < board_.rules.layers.size(); }

    double share_of(int net) const;
    Nm needs_of(int net, double amps) const;
    std::int64_t girth_for(int net, double amps) const;

    const ViaKind& via_kind(int net) const { return board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].via]; }

    Nm landing_margin(int net) const { return via_kind(net).pad / 2 + board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].clearance; }
    std::int64_t pad_halo_for(int net) const;
    void gather();

    bool fits(int net, Point at, Nm vip_inset = 0) const { return lands(world_, site_.surface_pads, rules_, net, at, true, vip_inset); }
    std::vector<Spot> far_spots(const PourLoad& load, int self, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, Nm max_distance = 0) const;

    template <typename Passable>
    std::vector<int> groups_of(const Rail& rail, Passable passable, std::vector<std::size_t>& held) const {
        std::vector<int> group(cells_, unowned);
        for (const Seat& from : rail.seats) {
            if (!from.seated || group[from.cell] != unowned || !passable(from.cell)) continue;
            const int id = static_cast<int>(held.size());
            held.push_back(0);
            std::deque<std::size_t> open{from.cell};
            group[from.cell] = id;
            while (!open.empty()) {
                const std::size_t at = open.front();
                open.pop_front();
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                    if (!grid_.inside(column, row)) continue;
                    const std::size_t next = grid_.index(column, row);
                    if (group[next] != unowned || !passable(next)) continue;
                    group[next] = id;
                    open.push_back(next);
                }
            }
        }
        for (const Seat& seat : rail.seats)
            if (seat.seated && group[seat.cell] != unowned) ++held[static_cast<std::size_t>(group[seat.cell])];
        return group;
    }

    void root_in(Rail& rail, const std::vector<int>& group, int widest);
    int best_group(const Rail& rail, const std::vector<int>& group, const std::vector<std::size_t>& held) const;
    void keep_widest();
    bool root_again(Rail& rail);
    void lift(Rail& rail);

    int others(const Rail& rail, std::size_t at) const { return claims_[at] - (rail.claimed[at] ? 1 : 0); }
    int barred(const Rail& rail, std::size_t at) const { return rail.settled ? firm_[at] - (rail.claimed[at] ? 1 : 0) : 0; }
    void own(Rail& rail, std::size_t at);
    void take(Rail& rail, std::size_t centre);
    std::size_t reach(Rail& rail, std::size_t most);
    void grow(Rail& rail);
    void swell(Rail& rail);
    std::size_t contested();
    PowerPlan spread();

    struct PhaseBDrop {
        std::size_t load_index = 0;
        double abs_amps = 0.0;
        PinDrop drop;
    };

    struct JudgeCache {
        std::vector<int> settled_owner;
        std::vector<char> called_drop;
        std::vector<std::optional<PinDrop>> phase_a_drops;
        std::vector<PhaseBDrop> phase_b_drops;
        std::vector<char> pre_guard_failed;
        bool guard_ran = false;
    };

    PowerPlan settle(std::vector<int> owner, std::vector<std::vector<std::size_t>>& necks, std::optional<std::size_t> floor = std::nullopt, bool strict = false, bool* screened = nullptr,
                     const PowerPlan* base_plan = nullptr, const std::vector<std::vector<std::size_t>>* base_necks = nullptr, const JudgeCache* base_cache = nullptr,
                     JudgeCache* cache_out = nullptr) const;
    void append_sense_voids(const Rail& rail, const std::vector<Point>& outline, const std::vector<int>& owner, std::vector<Box>& voids) const;
    bool judge_incremental(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, const std::vector<char>& diff_rails, const PowerPlan& base_plan,
                           const std::vector<std::vector<std::size_t>>& base_necks, const JudgeCache& base_cache, JudgeCache* cache_out) const;
    void judge(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, JudgeCache* cache_out = nullptr) const;

    const World& world_;
    const Board& board_;
    const PowerSite& site_;
    const PowerVariant variant_;
    const PlanRules rules_;
    const std::map<int, double> shares_;
    std::map<int, std::size_t> rail_of_;
    std::vector<PourLoad> loads_;
    std::vector<std::vector<Spot>> landings_;
    bool carrying_ = false;
    Nm loss_ = 0;
    std::size_t layer_ = 0, cells_ = 0;
    Grid grid_;
    std::vector<Rail> rails_;
    LayerSurvey local_survey_;
    const LayerSurvey* survey_ = nullptr;
    std::vector<int> seat_of_, claims_, firm_;
    std::map<std::string, std::size_t> pads_of_;
    std::vector<std::size_t> tight_;
    std::vector<double> memory_;
    struct ReachNode {
        double cost = 0;
        double step_w = 0;
        std::uint32_t came = 0;
        std::uint32_t cost_stamp = 0;
        std::uint32_t weight_stamp = 0;
    };
    struct ReachEntry {
        double cost = 0;
        std::size_t cell = 0;
    };
    std::vector<ReachNode> nodes_;
    std::vector<ReachEntry> open_;
    std::vector<std::size_t> path_;
    std::uint32_t cost_epoch_ = 0;
    std::vector<double> through_, carry_;
    std::vector<std::int64_t> horiz_;
    std::uint32_t sweep_ = 0;
    double press_ = 1;
    std::int64_t least_ = static_cast<std::int64_t>(constants::power_reach.value), solid_ = 1;
    Nm keep_ = 0;
    Nm gap_bound_ = 0;
    mutable std::map<std::size_t, std::vector<DropMemo>> drop_memo_;
    mutable std::size_t drop_misses_ = 0;
};

}

