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
#include <cmath>
#include <deque>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>

namespace schgen::route {
namespace {

constexpr int unowned = -1;
constexpr std::array<std::int64_t, 4> side_x{1, 0, -1, 0}, side_y{0, 1, 0, -1};
constexpr std::uint8_t flag_wanted = 1u;
constexpr std::uint8_t flag_roomy = static_cast<std::uint8_t>(std::uint8_t{1} << 1);
constexpr std::uint8_t flag_broad = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
constexpr std::uint8_t flag_centre = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
constexpr NamedConstant vip_inset_max_bloat{"vip_inset_max_bloat", 1.0e6, "nm", "policy",
    "maximum extra via-line span allowed when enforcing vip_edge_inset on a heavy-pin power drop before falling back to zero-inset placement"};
constexpr NamedConstant feed_routed_drop_trials{"feed_routed_drop_trials", 4, "sites", "policy",
    "most spaced legal multi-via pour landing lines probed with a routed outer-copper feeder search when straight and single-elbow prefixes are blocked for a heavy feed or draw pin"};
constexpr NamedConstant feed_routed_drop_budget{"feed_routed_drop_budget", 4000, "nodes", "policy",
    "per-target lattice search budget used when routing an outer-copper feeder track from a blocked heavy pin to an open multi-via pour landing line"};
constexpr NamedConstant relief_shy_pinch_limit{"relief_shy_pinch_limit", 500000, "nm", "policy",
    "pour width shortfall threshold below which local pinch relief allows relief_shy_extra_depth additional cell-borrowing steps from spacious neighbours"};
constexpr NamedConstant relief_shy_extra_depth{"relief_shy_extra_depth", 1, "cells", "policy",
    "additional local cell-borrowing depth and relief round headroom allowed when a pour is shy by less than relief_shy_pinch_limit"};
constexpr NamedConstant stitch_sort_batch{"stitch_sort_batch", 64, "sites", "policy",
    "initial partial sort batch size when choosing split-rail stitching via candidates closest to an anchor or corridor target"};
constexpr NamedConstant stitch_load_sort_mult{"stitch_load_sort_mult", 8, "sites", "policy",
    "multiplier on wanted per-load stitch count for the initial partial sort batch size"};
[[maybe_unused]] constexpr std::array route_power_local_registry{vip_inset_max_bloat, feed_routed_drop_trials, feed_routed_drop_budget, relief_shy_pinch_limit, relief_shy_extra_depth, stitch_sort_batch, stitch_load_sort_mult};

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

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

Nm apart_from(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1})), down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

Nm spacing(Point one, Point two) {
    const double across = static_cast<double>(one.x - two.x), down = static_cast<double>(one.y - two.y);
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

bool inside_outline(const std::vector<Point>& outline, Point at) {
    bool inside = false;
    for (std::size_t index = 0, last = outline.size() - 1; index < outline.size(); last = index++) {
        const Point a = outline[index], b = outline[last];
        if ((a.y > at.y) == (b.y > at.y)) continue;
        const __int128 cross = static_cast<__int128>(b.x - a.x) * (at.y - a.y) - static_cast<__int128>(at.x - a.x) * (b.y - a.y);
        if ((b.y > a.y) == (cross > 0)) inside = !inside;
    }
    return inside;
}

std::vector<Point> simplify_path(const std::vector<Point>& raw) {
    std::vector<Point> pts;
    for (const Point p : raw)
        if (pts.empty() || pts.back() != p) pts.push_back(p);
    std::vector<Point> out;
    for (const Point p : pts) {
        while (out.size() >= 2) {
            const Point a = out[out.size() - 2], b = out.back();
            const __int128 ax = b.x - a.x, ay = b.y - a.y, bx = p.x - b.x, by = p.y - b.y;
            if (ax * by == ay * bx && ax * bx + ay * by >= 0) out.pop_back();
            else break;
        }
        out.push_back(p);
    }
    if (out.size() == 1) out.push_back(out.front());
    return out;
}

bool within_neck_box(const Box& box, Point at) {
    const Nm reach = static_cast<Nm>(constants::neck_reach.value);
    const Nm across = std::max<Nm>({0, box.x0 - at.x, at.x - box.x1});
    const Nm down = std::max<Nm>({0, box.y0 - at.y, at.y - box.y1});
    return static_cast<double>(across) * static_cast<double>(across) + static_cast<double>(down) * static_cast<double>(down) <=
           static_cast<double>(reach) * static_cast<double>(reach);
}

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

std::pair<Nm, Nm> octilinear_step(int ux, int uy, Nm pitch) {
    if (ux == 0 || uy == 0) return {static_cast<Nm>(ux) * pitch, static_cast<Nm>(uy) * pitch};
    Nm diag = static_cast<Nm>(std::llround(static_cast<double>(pitch) * constants::diagonal_share.value));
    while (2 * static_cast<__int128>(diag) * diag < static_cast<__int128>(pitch) * pitch) ++diag;
    return {static_cast<Nm>(ux) * diag, static_cast<Nm>(uy) * diag};
}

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

Box plan_limit(const Board& board) {
    std::optional<Box> widest;
    for (const Layer& layer : board.rules.layers)
        for (const Region& region : layer.regions) {
            if (region.outline.empty()) continue;
            Box hull{region.outline.front().x, region.outline.front().y, region.outline.front().x, region.outline.front().y};
            for (const Point& corner : region.outline) hull = layout::united(hull, Box{corner.x, corner.y, corner.x, corner.y});
            if (!widest || (hull.x1 - hull.x0) * (hull.y1 - hull.y0) > (widest->x1 - widest->x0) * (widest->y1 - widest->y0)) widest = hull;
        }
    if (widest) return *widest;
    const Nm edge = board.rules.edge_clearance;
    return {board.outline.x0 + edge, board.outline.y0 + edge, board.outline.x1 - edge, board.outline.y1 - edge};
}

std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted, std::int64_t r0 = 0, std::int64_t r1 = -1, std::int64_t c0 = 0, std::int64_t c1 = -1) {
    using Vertex = std::pair<std::int64_t, std::int64_t>;
    std::multimap<Vertex, Vertex> edges;
    const auto same = [&](std::int64_t column, std::int64_t row) { return grid.inside(column, row) && part[grid.index(column, row)] == wanted; };
    const std::int64_t row_start = std::max<std::int64_t>(0, r0);
    const std::int64_t row_end = r1 < 0 ? grid.rows - 1 : std::min(grid.rows - 1, r1);
    const std::int64_t col_start = std::max<std::int64_t>(0, c0);
    const std::int64_t col_end = c1 < 0 ? grid.columns - 1 : std::min(grid.columns - 1, c1);
    for (std::int64_t row = row_start; row <= row_end; ++row)
        for (std::int64_t column = col_start; column <= col_end; ++column) {
            if (!same(column, row)) continue;
            if (!same(column, row - 1)) edges.emplace(Vertex{column, row}, Vertex{column + 1, row});
            if (!same(column + 1, row)) edges.emplace(Vertex{column + 1, row}, Vertex{column + 1, row + 1});
            if (!same(column, row + 1)) edges.emplace(Vertex{column + 1, row + 1}, Vertex{column, row + 1});
            if (!same(column - 1, row)) edges.emplace(Vertex{column, row + 1}, Vertex{column, row});
        }
    std::vector<Vertex> best;
    __int128 best_area = 0;
    while (!edges.empty()) {
        std::vector<Vertex> loop;
        Vertex from = edges.begin()->first, to = edges.begin()->second;
        const Vertex start = from;
        edges.erase(edges.begin());
        loop.push_back(from);
        while (to != start) {
            loop.push_back(to);
            const auto range = edges.equal_range(to);
            auto pick = range.first;
            std::int64_t pick_turn = 0;
            bool found = false;
            for (auto candidate = range.first; candidate != range.second; ++candidate) {
                const std::int64_t turn = (to.first - from.first) * (candidate->second.second - to.second) - (to.second - from.second) * (candidate->second.first - to.first);
                if (!found || turn > pick_turn) {
                    pick = candidate;
                    pick_turn = turn;
                    found = true;
                }
            }
            if (!found) break;
            from = to;
            to = pick->second;
            edges.erase(pick);
        }
        __int128 area = 0;
        for (std::size_t index = 0, last = loop.size() - 1; index < loop.size(); last = index++)
            area += static_cast<__int128>(loop[last].first) * loop[index].second - static_cast<__int128>(loop[index].first) * loop[last].second;
        if (area < 0) area = -area;
        if (area > best_area) {
            best_area = area;
            best = loop;
        }
    }
    std::vector<Point> outline;
    for (std::size_t index = 0; index < best.size(); ++index) {
        const Vertex& before = best[(index + best.size() - 1) % best.size()];
        const Vertex& here = best[index];
        const Vertex& after = best[(index + 1) % best.size()];
        if ((here.first - before.first) * (after.second - here.second) == (here.second - before.second) * (after.first - here.first)) continue;
        outline.push_back(grid.corner(here.first, here.second));
    }
    return outline;
}

bool lands(const World& world, const std::map<int, std::vector<Box>>& surface_pads, const PlanRules& rules, int net, Point at, bool require_dam = true, Nm vip_inset = 0) {
    const auto own = surface_pads.find(net);
    if (!rules.pad_vias && own != surface_pads.end())
        for (const Box& box : own->second)
            if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return false;
    const Item probe = via(world.board(), net, at);
    return within(probe.shape, world.board().outline, world.board().rules.edge_clearance) && world.conflicts(probe).empty() &&
           (!require_dam || world.has_pad_mask_dam(probe, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset));
}

LayerSurvey build_layer_survey(const World& world, std::size_t layer, Nm cell, Nm clearance) {
    const Board& board = world.board();
    const Box limit = plan_limit(board);
    const Grid grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    LayerSurvey out;
    out.origin = grid.origin;
    out.cell = grid.cell;
    out.columns = grid.columns;
    out.rows = grid.rows;
    out.clearance = clearance;
    if (grid.columns <= 0 || grid.rows <= 0) return out;
    const std::size_t cells = static_cast<std::size_t>(grid.columns * grid.rows);
    out.shut.assign(cells, 0);
    out.foreign.assign(cells, {});
    std::vector<std::size_t> scratch;
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            const std::size_t at = grid.index(column, row);
            const Point centre = grid.centre(column, row);
            for (const Box& box : board.rules.layers[layer].voids)
                if (centre.x >= box.x0 - cell && centre.x <= box.x1 + cell && centre.y >= box.y0 - cell && centre.y <= box.y1 + cell) out.shut[at] = 1;
            world.conflicts_into(Item{ItemKind::track, no_net, layer, layer, disc(centre, cell / 2), 0, {}, clearance}, scratch);
            for (const std::size_t id : scratch) {
                const int net = world.item(id).net;
                if (net == no_net) out.shut[at] = 1;
                else if (std::find(out.foreign[at].begin(), out.foreign[at].end(), net) == out.foreign[at].end()) out.foreign[at].push_back(net);
            }
        }
    return out;
}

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

Nm coarse_floor(Nm value, Nm origin, Nm step) {
    const Nm offset = value - origin;
    return offset >= 0 ? offset / step : -((-offset + step - 1) / step);
}

bool same_drop(const PinDrop& one, const PinDrop& two) {
    return one.net == two.net && one.pin == two.pin && one.face == two.face && one.from == two.from && one.width == two.width && one.vias == two.vias && one.path == two.path &&
           one.widths == two.widths && one.pad_face == two.pad_face && one.pad_stubs == two.pad_stubs && one.pad_stub_width == two.pad_stub_width;
}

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

std::optional<PinDrop> find_opposite_face_drop(const OppFaceHandoffInput& in) {
    const std::size_t layer_count = in.board.rules.layers.size();
    if (layer_count < 2 || in.pad.first != in.pad.last) return std::nullopt;
    const std::size_t face = in.pad.first;
    if (face != 0 && face + 1 != layer_count) return std::nullopt;
    const std::size_t opp_face = face == 0 ? layer_count - 1 : 0;
    const Layer& skin = in.board.rules.layers[face];
    const Layer& opp_skin = in.board.rules.layers[opp_face];
    if (skin.copper <= 0 || opp_skin.copper <= 0 || !in.board.routable(in.net, opp_face)) return std::nullopt;
    const NetClass& entry = in.board.rules.classes[in.board.nets[static_cast<std::size_t>(in.net)].net_class];
    const ViaKind& kind = in.board.rules.vias[entry.via];
    const std::size_t needed_vias = vias_for(in.amps, kind.drill);
    if (needed_vias <= 1) return std::nullopt;
    const Nm closest = kind.drill + in.board.rules.hole_spacing;
    const Nm same_face_width = std::max(width_for(in.amps, skin.copper, false), entry.track);
    const Nm opp_width = std::max(width_for(in.amps, opp_skin.copper, false), entry.track);
    const Box box = in.pad.shape.bound();
    const Point from = centre_of(in.pad);
    const Nm pad_w = box.x1 - box.x0, pad_h = box.y1 - box.y0;
    const Nm half_w = pad_w / 2, half_h = pad_h / 2;
    const Nm pad_stub_w = std::min(same_face_width, std::max(entry.track, std::min(pad_w, pad_h)));
    const Nm sense_gap = entry.clearance + (in.board.rules.least_track + 1) / 2;
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm neck_reach_nm = static_cast<Nm>(constants::neck_reach.value);
    const std::size_t trial_limit = static_cast<std::size_t>(constants::drop_trials.value);
    const auto clear_local = [&](const Item& item) {
        if (in.note_probe) in.note_probe(item.shape.bound());
        if (!schgen::route::within(item.shape, in.board.outline, in.board.rules.edge_clearance)) return false;
        if (!in.world.conflicts(item).empty()) return false;
        for (const Item& other : in.near) {
            if (other.last < item.first || item.last < other.first) continue;
            if (other.net != item.net && !apart(item.shape, other.shape, in.board.rules.between(item, other, in.board.nets))) return false;
            if (item.drill > 0 && other.drill > 0 &&
                !apart(disc(drill_center(item), item.drill / 2), disc(drill_center(other), other.drill / 2), in.board.rules.hole_spacing))
                return false;
        }
        return true;
    };
    const std::size_t sq_cols = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(needed_vias))));
    const std::size_t sq_rows = (needed_vias + sq_cols - 1) / sq_cols;
    std::vector<std::pair<std::size_t, std::size_t>> shapes{{sq_cols, sq_rows}};
    if (sq_rows != sq_cols) shapes.emplace_back(sq_rows, sq_cols);
    if (static_cast<Nm>(needed_vias - 1) * closest <= 2 * neck_reach_nm) {
        const std::pair<std::size_t, std::size_t> horiz{needed_vias, 1}, vert{1, needed_vias};
        if (std::find(shapes.begin(), shapes.end(), horiz) == shapes.end()) shapes.push_back(horiz);
        if (std::find(shapes.begin(), shapes.end(), vert) == shapes.end()) shapes.push_back(vert);
    }
    struct GangCandidate {
        Nm away = 0;
        Point gang_hub{};
        std::vector<Point> gang_vias;
        std::vector<std::pair<Point, Point>> pad_stubs;
        std::vector<Point> opp_spokes;
    };
    std::vector<GangCandidate> gangs;
    const Nm fine_step = std::max<Nm>(1, std::min(in.step_cell, static_cast<Nm>(constants::current_cell.value)));
    const Nm out_off = kind.pad / 2 + mask_dam;
    const Nm opp_rad = opp_width / 2;
    const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
    for (const auto& [cols, rows] : shapes) {
        const Nm gw = static_cast<Nm>(cols - 1) * closest;
        const Nm gh = static_cast<Nm>(rows - 1) * closest;
        std::vector<std::pair<Nm, Point>> centers;
        const std::array priority_centers{
            from,
            Point{box.x1 + out_off + gw / 2, from.y},
            Point{box.x0 - out_off - gw / 2, from.y},
            Point{from.x, box.y1 + out_off + gh / 2},
            Point{from.x, box.y0 - out_off - gh / 2},
        };
        for (const Point gc : priority_centers) {
            const Nm d = apart_from(gc, box);
            if (d <= neck_reach_nm) centers.emplace_back(d, gc);
        }
        for (Nm dy = -half_h - neck_reach_nm; dy <= half_h + neck_reach_nm; dy += in.step_cell > 0 ? in.step_cell : fine_step) {
            for (Nm dx = -half_w - neck_reach_nm; dx <= half_w + neck_reach_nm; dx += in.step_cell > 0 ? in.step_cell : fine_step) {
                const Point gc{from.x + dx, from.y + dy};
                const Nm d = apart_from(gc, box);
                if (d <= neck_reach_nm) centers.emplace_back(d, gc);
            }
        }
        std::stable_sort(centers.begin(), centers.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Point> tried_centers;
        for (const auto& center_entry : centers) {
            const Point gc = center_entry.second;
            if (tried_centers.size() >= trial_limit) break;
            if (std::any_of(tried_centers.begin(), tried_centers.end(), [&](Point done) { return spacing(done, gc) < fine_step; })) continue;
            const Nm x0 = gc.x - gw / 2, y0 = gc.y - gh / 2;
            std::vector<Point> gang_vias;
            gang_vias.reserve(needed_vias);
            bool vias_ok = true;
            __int128 sum_x = 0, sum_y = 0;
            for (std::size_t r = 0; r < rows && gang_vias.size() < needed_vias && vias_ok; ++r) {
                for (std::size_t c = 0; c < cols && gang_vias.size() < needed_vias; ++c) {
                    const Point pt{x0 + static_cast<Nm>(c) * closest, y0 + static_cast<Nm>(r) * closest};
                    if (!within_neck_box(box, pt) || !in.spot_ok(pt, in.vip_inset) || !in.gang_pour_ok(pt) ||
                        std::any_of(in.used_drills.begin(), in.used_drills.end(), [&](Point prev) { return spacing(pt, prev) < closest; })) {
                        vias_ok = false;
                        break;
                    }
                    gang_vias.push_back(pt);
                    sum_x += pt.x;
                    sum_y += pt.y;
                }
            }
            if (!vias_ok || gang_vias.size() != needed_vias) continue;
            const Point gang_hub{static_cast<Nm>(sum_x / static_cast<__int128>(needed_vias)), static_cast<Nm>(sum_y / static_cast<__int128>(needed_vias))};
            Point pad_anchor = from;
            if (in.tapped) {
                const Nm dx = gang_hub.x - from.x, dy = gang_hub.y - from.y;
                if (std::abs(dx) > std::abs(dy)) pad_anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                else if (std::abs(dy) > std::abs(dx)) pad_anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                else {
                    const Nm shift = std::min(half_w, half_h);
                    pad_anchor = {from.x + (dx >= 0 ? shift : -shift), from.y + (dy >= 0 ? shift : -shift)};
                }
            }
            std::vector<std::pair<Point, Point>> pad_stubs;
            std::vector<Item> stub_items;
            bool stubs_ok = true;
            for (const Point vp : gang_vias) {
                if (vp == pad_anchor || contains_disc(in.pad.shape, vp, kind.drill / 2)) continue;
                Item stub{ItemKind::track, in.net, face, face, capsule(pad_anchor, vp, (pad_stub_w + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(stub)) {
                    stubs_ok = false;
                    break;
                }
                pad_stubs.emplace_back(pad_anchor, vp);
                stub_items.push_back(std::move(stub));
            }
            if (!stubs_ok) continue;
            if (in.tapped && !stub_items.empty()) {
                const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                    return std::all_of(stub_items.begin(), stub_items.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                });
                if (!sense_open) continue;
            }
            std::vector<Point> opp_spokes;
            bool spokes_ok = true;
            for (const Point vp : gang_vias) {
                const Nm dx = vp.x - gang_hub.x, dy = vp.y - gang_hub.y;
                if (static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy <= static_cast<__int128>(opp_rad) * opp_rad) continue;
                Item spoke{ItemKind::track, in.net, opp_face, opp_face, capsule(gang_hub, vp, (opp_width + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(spoke)) {
                    spokes_ok = false;
                    break;
                }
                opp_spokes.push_back(vp);
            }
            if (!spokes_ok) continue;
            tried_centers.push_back(gc);
            gangs.push_back({apart_from(gang_hub, box), gang_hub, std::move(gang_vias), std::move(pad_stubs), std::move(opp_spokes)});
        }
    }
    if (gangs.empty()) return std::nullopt;
    std::stable_sort(gangs.begin(), gangs.end(), [](const GangCandidate& a, const GangCandidate& b) { return a.away < b.away; });
    const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
    const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
    const Nm step_cell = std::max<Nm>(1, in.step_cell);
    const Nm widest = needed_vias > 1 ? std::max(closest, in.needs / static_cast<Nm>(needed_vias - 1)) : closest;
    const std::size_t steps = widest > closest ? static_cast<std::size_t>((widest - closest) / step_cell) : 0;
    const Nm max_ray = in.reach + std::max(pad_w, pad_h);
    const std::size_t max_gangs = std::min(gangs.size(), trial_limit);
    std::optional<PinDrop> best;
    std::size_t best_hits = 0;
    Nm best_away = std::numeric_limits<Nm>::max();
    for (std::size_t g_idx = 0; g_idx < max_gangs; ++g_idx) {
        const GangCandidate& cand = gangs[g_idx];
        const auto spread_spot_ok = [&](Point spot) {
            if (!in.spot_ok(spot, in.vip_inset) || !in.spread_pour_ok(spot)) return false;
            if (std::any_of(cand.gang_vias.begin(), cand.gang_vias.end(), [&](Point g) { return spacing(spot, g) < closest; })) return false;
            if (std::any_of(in.used_drills.begin(), in.used_drills.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return false;
            return true;
        };
        const auto eval_opp = [&](Point start, Nm step_x, Nm step_y, const std::vector<Point>& prefix, std::size_t& out_hits) -> std::optional<PinDrop> {
            std::vector<Point> spread_vias;
            spread_vias.reserve(needed_vias);
            for (std::size_t step = 0; step < needed_vias; ++step) {
                const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                if (!spread_spot_ok(spot)) return std::nullopt;
                spread_vias.push_back(spot);
            }
            std::vector<Point> raw = prefix;
            raw.push_back(spread_vias.back());
            const std::vector<Point> simplified = simplify_path(raw);
            if (simplified.size() < 2) return std::nullopt;
            for (std::size_t idx = 0; idx + 1 < simplified.size(); ++idx) {
                Item seg{ItemKind::track, in.net, opp_face, opp_face, capsule(simplified[idx], simplified[idx + 1], (opp_width + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(seg)) return std::nullopt;
            }
            std::vector<Point> all_vias = cand.gang_vias;
            all_vias.insert(all_vias.end(), spread_vias.begin(), spread_vias.end());
            const Nm has = in.measure_vias(all_vias, spread_vias.front());
            if (has < 0) return std::nullopt;
            out_hits = in.overlap_hits ? in.overlap_hits(all_vias) : 0;
            std::vector<Point> full_path;
            std::vector<Nm> full_widths;
            if (!cand.opp_spokes.empty()) {
                full_path.push_back(cand.opp_spokes.front());
                full_path.push_back(cand.gang_hub);
                full_widths.push_back(opp_width);
                for (std::size_t s_idx = 1; s_idx < cand.opp_spokes.size(); ++s_idx) {
                    full_path.push_back(cand.opp_spokes[s_idx]);
                    full_widths.push_back(opp_width);
                    full_path.push_back(cand.gang_hub);
                    full_widths.push_back(opp_width);
                }
                full_path.insert(full_path.end(), simplified.begin() + 1, simplified.end());
            } else {
                full_path = simplified;
            }
            full_widths.insert(full_widths.end(), simplified.size() - 1, opp_width);
            return PinDrop{in.net, in.pad.owner, opp_face, cand.gang_hub, opp_width, in.needs, has, std::move(all_vias), std::move(full_path), std::move(full_widths), face, cand.pad_stubs, pad_stub_w};
        };
        const auto search_opp_spread = [&](const auto& make_at, Nm away, bool& legal_found) {
            for (std::size_t spread = steps + 1; spread-- > 0;) {
                std::size_t hits = 0;
                const std::optional<PinDrop> line = make_at(closest + static_cast<Nm>(spread) * step_cell, hits);
                if (!line) continue;
                legal_found = true;
                if (line->has < in.needs) break;
                std::size_t low = 0, high = spread;
                std::optional<PinDrop> kept = line;
                std::size_t kept_hits = hits;
                while (low < high) {
                    const std::size_t mid = low + (high - low) / 2;
                    std::size_t mid_hits = 0;
                    const std::optional<PinDrop> closer = make_at(closest + static_cast<Nm>(mid) * step_cell, mid_hits);
                    if (closer && closer->has >= in.needs) {
                        kept = closer;
                        kept_hits = mid_hits;
                        high = mid;
                    } else {
                        low = mid + 1;
                    }
                }
                if (!best || kept_hits > best_hits || (kept_hits == best_hits && away < best_away)) {
                    best = std::move(kept);
                    best_hits = kept_hits;
                    best_away = away;
                }
                return true;
            }
            return false;
        };
        for (const bool diagonal : {false, true}) {
            const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
            struct RaySpot {
                Nm away = 0;
                Point start;
                int ux = 0, uy = 0;
            };
            std::vector<RaySpot> ray_spots;
            for (const auto& [ux, uy] : dirs) {
                for (Nm dist = step_cell; dist <= max_ray; dist += step_cell) {
                    const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                    const Point start{cand.gang_hub.x + static_cast<Nm>(ux) * delta, cand.gang_hub.y + static_cast<Nm>(uy) * delta};
                    const Nm away = apart_from(start, box);
                    if (away > in.reach) break;
                    if (!in.spread_pour_ok(start)) continue;
                    ray_spots.push_back({away, start, ux, uy});
                }
            }
            std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& a, const RaySpot& b) { return a.away < b.away; });
            std::vector<Point> tried_starts;
            for (const RaySpot& spot : ray_spots) {
                if (tried_starts.size() >= trial_limit) break;
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                if (!spread_spot_ok(spot.start)) continue;
                bool legal_found = false;
                const std::vector<Point> prefix{cand.gang_hub, spot.start};
                const bool found = search_opp_spread(
                    [&](Nm pitch, std::size_t& hits) {
                        const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                        return eval_opp(spot.start, step_x, step_y, prefix, hits);
                    },
                    spot.away, legal_found);
                if (found && !in.overlap_hits) return best;
                if (legal_found) tried_starts.push_back(spot.start);
            }
        }
        if (best) return best;
        std::vector<std::pair<Nm, Point>> grid_spots;
        for (Nm y = cand.gang_hub.y - max_ray; y <= cand.gang_hub.y + max_ray; y += step_cell) {
            for (Nm x = cand.gang_hub.x - max_ray; x <= cand.gang_hub.x + max_ray; x += step_cell) {
                const Point pt{x, y};
                const Nm away = apart_from(pt, box);
                if (away > in.reach || !in.spread_pour_ok(pt)) continue;
                grid_spots.emplace_back(away, pt);
            }
        }
        std::stable_sort(grid_spots.begin(), grid_spots.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Point> tried_starts;
        for (const auto& grid_entry : grid_spots) {
            const Nm away = grid_entry.first;
            const Point start = grid_entry.second;
            if (tried_starts.size() >= trial_limit) break;
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            if (!spread_spot_ok(start)) continue;
            const Nm ex = start.x - cand.gang_hub.x, ey = start.y - cand.gang_hub.y;
            if (ex == 0 && ey == 0) continue;
            const Nm ax = std::abs(ex), ay = std::abs(ey);
            std::vector<std::vector<Point>> prefixes;
            if (ax == 0 || ay == 0 || ax == ay) {
                prefixes.push_back({cand.gang_hub, start});
            } else {
                const Nm diag = std::min(ax, ay);
                const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                prefixes.push_back({cand.gang_hub, {cand.gang_hub.x + sx * diag, cand.gang_hub.y + sy * diag}, start});
                const Point card_elbow = ax > ay ? Point{cand.gang_hub.x + sx * (ax - diag), cand.gang_hub.y} : Point{cand.gang_hub.x, cand.gang_hub.y + sy * (ay - diag)};
                prefixes.push_back({cand.gang_hub, card_elbow, start});
            }
            bool legal_found = false;
            for (const bool diagonal : {false, true}) {
                std::vector<std::pair<int, int>> ordered_dirs;
                for (const auto& d : (diagonal ? diagonal_dirs : cardinal_dirs)) ordered_dirs.push_back(d);
                std::stable_sort(ordered_dirs.begin(), ordered_dirs.end(), [&](const auto& a, const auto& b) {
                    return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey >
                           static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                });
                for (const auto& dir : ordered_dirs) {
                    for (const std::vector<Point>& prefix : prefixes) {
                        const bool found = search_opp_spread(
                            [&](Nm pitch, std::size_t& hits) {
                                const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                return eval_opp(start, step_x, step_y, prefix, hits);
                            },
                            away, legal_found);
                        if (found && !in.overlap_hits) return best;
                        if (found) break;
                    }
                }
            }
            if (legal_found) tried_starts.push_back(start);
        }
        if (best) return best;
    }
    return best;
}

class Planner {
public:
    Planner(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant, const PlanRules& rules,
            const std::map<int, double>& shares = {})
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

    PowerPlan run() {
        survey();
        seat();
        open_up();
        keep_widest();
        open_up();
        claims_.assign(cells_, 0);
        firm_.assign(cells_, 0);
        memory_.assign(cells_, 0);
        for (Rail& rail : rails_) grow(rail);
        std::vector<std::size_t> disputed;
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::power_rounds.value); ++round) {
            const std::size_t count = contested();
            disputed.push_back(count);
            if (count == 0) break;
            press_ *= variant_.press;
            for (Rail& rail : rails_) {
                lift(rail);
                grow(rail);
            }
        }
        std::vector<std::size_t> order(rails_.size());
        for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
        for (Rail& rail : rails_) lift(rail);
        for (Rail& rail : rails_) rail.settled = true;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const Rail& one = rails_[a];
            const Rail& two = rails_[b];
            if ((one.trunk > least_) != (two.trunk > least_)) return one.trunk > least_;
            if (variant_.settle_laid) return false;
            return one.trunk > least_ && one.trunk != two.trunk ? one.trunk > two.trunk : one.sought > two.sought;
        });
        for (const std::size_t index : order) {
            Rail& rail = rails_[index];
            if (!root_again(rail)) continue;
            reach(rail, std::numeric_limits<std::size_t>::max());
            swell(rail);
        }
        const auto orphaned_sole_amps_of = [&](const Rail& rail) {
            const double anchor_floor = constants::feed_anchor_amps.value;
            std::size_t feeds = 0, draws = 0;
            for (const Seat& seat : rail.seats) {
                if (!seat.seated) continue;
                if (seat.amps >= anchor_floor) ++feeds;
                else if (-seat.amps >= anchor_floor) ++draws;
            }
            double missed = 0.0;
            for (const Seat& seat : rail.seats) {
                if (!seat.seated || rail.centre[seat.cell]) continue;
                const bool is_sole_feed = feeds == 1 && seat.amps >= anchor_floor;
                const bool is_sole_draw = draws == 1 && -seat.amps >= anchor_floor;
                if ((is_sole_feed || is_sole_draw) && needs_of(rail.net, std::abs(seat.amps)) > rules_.least)
                    missed += std::abs(seat.amps);
            }
            return missed;
        };
        double orphaned_before = 0.0;
        std::vector<char> had_orphan(rails_.size(), 0);
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            const double missed = orphaned_sole_amps_of(rails_[index]);
            if (missed > 0.0) {
                orphaned_before += missed;
                had_orphan[index] = 1;
            }
        }
        if (orphaned_before > 0.0) {
            std::vector<std::size_t> saved_roots(rails_.size(), 0);
            std::vector<std::vector<char>> saved_owned(rails_.size()), saved_claimed(rails_.size()), saved_centre(rails_.size());
            std::vector<std::vector<std::uint8_t>> saved_flags(rails_.size());
            std::vector<std::vector<std::size_t>> saved_parent(rails_.size()), saved_trail(rails_.size());
            std::vector<std::vector<std::int64_t>> saved_girth(rails_.size());
            std::vector<double> saved_heaviest(rails_.size(), 0);
            for (std::size_t index = 0; index < rails_.size(); ++index) {
                saved_roots[index] = rails_[index].root;
                saved_owned[index] = rails_[index].owned;
                saved_claimed[index] = rails_[index].claimed;
                saved_centre[index] = rails_[index].centre;
                saved_flags[index] = rails_[index].flags;
                saved_parent[index] = rails_[index].parent;
                saved_trail[index] = rails_[index].trail;
                saved_girth[index] = rails_[index].girth;
                saved_heaviest[index] = rails_[index].heaviest;
            }
            const std::vector<int> saved_claims = claims_, saved_firm = firm_;
            for (Rail& rail : rails_) lift(rail);
            std::vector<std::size_t> promoted_order = order;
            std::stable_sort(promoted_order.begin(), promoted_order.end(), [&](std::size_t a, std::size_t b) {
                if (had_orphan[a] != had_orphan[b]) return had_orphan[a] != 0;
                return rails_[a].trunk > rails_[b].trunk;
            });
            for (const std::size_t index : promoted_order) {
                Rail& rail = rails_[index];
                if (!root_again(rail)) continue;
                reach(rail, std::numeric_limits<std::size_t>::max());
                swell(rail);
            }
            double orphaned_after = 0.0;
            for (const Rail& rail : rails_) orphaned_after += orphaned_sole_amps_of(rail);
            if (orphaned_after >= orphaned_before) {
                for (std::size_t index = 0; index < rails_.size(); ++index) {
                    rails_[index].root = saved_roots[index];
                    rails_[index].owned = std::move(saved_owned[index]);
                    rails_[index].claimed = std::move(saved_claimed[index]);
                    rails_[index].centre = std::move(saved_centre[index]);
                    rails_[index].flags = std::move(saved_flags[index]);
                    rails_[index].parent = std::move(saved_parent[index]);
                    rails_[index].trail = std::move(saved_trail[index]);
                    rails_[index].girth = std::move(saved_girth[index]);
                    rails_[index].heaviest = saved_heaviest[index];
                }
                claims_ = saved_claims;
                firm_ = saved_firm;
            }
        }
        PowerPlan plan = spread();
        plan.disputed = std::move(disputed);
        return plan;
    }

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

    bool bare(const Rail& rail, std::size_t at) const {
        return !survey_->shut[at] && !rail.sensed[at] && std::none_of(survey_->foreign[at].begin(), survey_->foreign[at].end(), [&](int other) { return other != rail.net; });
    }

    void survey() {
        const auto found = site_.surveys.find(layer_);
        if (found != site_.surveys.end() && found->second && world_.size() == board_.fixed.size() && found->second->origin == grid_.origin && found->second->cell == grid_.cell &&
            found->second->columns == grid_.columns && found->second->rows == grid_.rows && found->second->clearance == keep_) {
            survey_ = found->second.get();
            return;
        }
        local_survey_ = build_layer_survey(world_, layer_, grid_.cell, keep_);
        survey_ = &local_survey_;
    }

    bool clear_of(const Item& item, const std::vector<Item>& near) const {
        for (const Item& other : near) {
            if (other.last < item.first || item.last < other.first) continue;
            if (other.net != item.net && !apart(item.shape, other.shape, board_.rules.between(item, other, board_.nets))) return false;
            if (item.drill > 0 && other.drill > 0 && !apart(disc(drill_center(item), item.drill / 2), disc(drill_center(other), other.drill / 2), board_.rules.hole_spacing)) return false;
        }
        return true;
    }

    std::vector<char> self_mask(const std::vector<int>& owner, int self, std::int64_t first_row, std::int64_t last_row, std::int64_t first_column, std::int64_t last_column) const {
        std::vector<char> mask;
        for (std::int64_t row = first_row; row <= last_row; ++row)
            for (std::int64_t column = first_column; column <= last_column; ++column) mask.push_back(owner[grid_.index(column, row)] == self ? char{1} : char{0});
        return mask;
    }

    static std::vector<char> picture_slice(const IslandPicture& picture, const PictureRecord& record) {
        std::vector<char> slice;
        for (Nm row = record.first_row; row <= record.last_row; ++row)
            for (Nm column = record.first_column; column <= record.last_column; ++column)
                slice.push_back(picture.copper[static_cast<std::size_t>(row * picture.columns + column)]);
        return slice;
    }

    static void note_measure(DropTrace& trace, const Islands& islands, const std::vector<std::size_t>& under, Point first, const Box& window) {
        MeasureRecord record{first, window, under.empty(), 0};
        if (!under.empty()) {
            const std::size_t island = under.front();
            const IslandPicture& picture = islands.picture(island);
            std::size_t slot = trace.pictures.size();
            for (std::size_t at = 0; at < trace.pictures.size(); ++at)
                if (trace.pictures[at].island == island) slot = at;
            if (slot == trace.pictures.size()) {
                PictureRecord fresh;
                fresh.origin = picture.origin;
                fresh.step = picture.step;
                fresh.columns = picture.columns;
                fresh.rows = picture.rows;
                fresh.island = island;
                trace.pictures.push_back(std::move(fresh));
            }
            PictureRecord& kept = trace.pictures[slot];
            const Nm first_column = std::max<Nm>(0, coarse_floor(window.x0, picture.origin.x, picture.step) - 1);
            const Nm last_column = std::min<Nm>(picture.columns - 1, coarse_floor(window.x1, picture.origin.x, picture.step) + 1);
            const Nm first_row = std::max<Nm>(0, coarse_floor(window.y0, picture.origin.y, picture.step) - 1);
            const Nm last_row = std::min<Nm>(picture.rows - 1, coarse_floor(window.y1, picture.origin.y, picture.step) + 1);
            if (first_column <= last_column && first_row <= last_row) {
                const bool empty = kept.last_column < kept.first_column || kept.last_row < kept.first_row;
                kept.first_column = empty ? first_column : std::min(kept.first_column, first_column);
                kept.last_column = empty ? last_column : std::max(kept.last_column, last_column);
                kept.first_row = empty ? first_row : std::min(kept.first_row, first_row);
                kept.last_row = empty ? last_row : std::max(kept.last_row, last_row);
            }
            record.picture = slot;
        }
        trace.measures.push_back(record);
    }

    std::vector<PinDrop> nearby_drops(const std::optional<Box>& probes, const std::vector<PinDrop>& chosen) const {
        std::vector<PinDrop> out;
        if (!probes) return out;
        const Nm grow = gap_bound_ + 1;
        const Box reach{probes->x0 - grow, probes->y0 - grow, probes->x1 + grow, probes->y1 + grow};
        for (const PinDrop& drop : chosen) {
            const std::vector<Item> items = drop_items(board_, {drop});
            if (std::any_of(items.begin(), items.end(), [&](const Item& item) {
                    const Box bound = item.shape.bound();
                    return bound.x0 <= reach.x1 && reach.x0 <= bound.x1 && bound.y0 <= reach.y1 && reach.y0 <= bound.y1;
                }))
                out.push_back(drop);
        }
        return out;
    }

    bool trace_holds(const DropTrace& trace, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                     const std::vector<PinDrop>& chosen) const {
        const int self = static_cast<int>(rail_of_.at(load.net));
        if (self_mask(owner, self, trace.first_row, trace.last_row, trace.first_column, trace.last_column) != trace.mask) return false;
        const Nm margin = landing_margin(load.net);
        for (const auto& [spot, held] : trace.holds)
            if (on.holds(load.net, Point{spot.first, spot.second}, margin, &grid) != (held != 0)) return false;
        const std::vector<PinDrop> nearby = nearby_drops(trace.probes, chosen);
        if (nearby.size() != trace.nearby.size()) return false;
        for (std::size_t at = 0; at < nearby.size(); ++at)
            if (!same_drop(nearby[at], trace.nearby[at])) return false;
        std::vector<std::pair<std::size_t, std::size_t>> checked;
        for (const MeasureRecord& record : trace.measures) {
            const std::vector<std::size_t> under = islands.under(via(board_, load.net, record.first));
            if (under.empty() != record.bare) return false;
            if (under.empty()) continue;
            const PictureRecord& kept = trace.pictures[record.picture];
            const IslandPicture& picture = islands.picture(under.front());
            if (picture.origin != kept.origin || picture.step != kept.step || picture.columns != kept.columns || picture.rows != kept.rows) return false;
            const std::pair<std::size_t, std::size_t> key{record.picture, under.front()};
            if (std::find(checked.begin(), checked.end(), key) != checked.end()) continue;
            if (picture_slice(picture, kept) != kept.copper) return false;
            checked.push_back(key);
        }
        return true;
    }

    std::optional<PinDrop> cached_drop_for(std::size_t index, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                                           const std::vector<PinDrop>& chosen, std::deque<Item>& made) const {
        std::vector<DropMemo>& memos = drop_memo_[index];
        for (const DropMemo& memo : memos)
            if (memo.amps == load.amps && trace_holds(memo.trace, load, owner, on, grid, islands, chosen)) return memo.result;
        ++drop_misses_;
        DropMemo memo;
        memo.amps = load.amps;
        memo.result = drop_for(load, owner, on, grid, islands, chosen, made, &memo.trace);
        for (PictureRecord& kept : memo.trace.pictures) kept.copper = picture_slice(islands.picture(kept.island), kept);
        memo.trace.nearby = nearby_drops(memo.trace.probes, chosen);
        const std::optional<PinDrop> result = memo.result;
        memos.insert(memos.begin(), std::move(memo));
        if (memos.size() > static_cast<std::size_t>(constants::drop_memo_depth.value)) memos.pop_back();
        return result;
    }

    std::optional<PinDrop> drop_for(const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands, const std::vector<PinDrop>& chosen,
                                    std::deque<Item>& made, DropTrace* trace = nullptr) const {
        const double amps = std::abs(load.amps);
        const Nm need_reach = needs_of(load.net, amps);
        if (amps == 0 || need_reach <= rules_.least) return std::nullopt;
        std::size_t positive_feed_load_count = 0;
        for (const PourLoad& other : loads_)
            if (other.net == load.net && other.amps > 0.0) ++positive_feed_load_count;
        const bool primary_feed = amps >= constants::feed_anchor_amps.value || (load.amps > 0.0 && positive_feed_load_count == 1);
        const Nm reach = primary_feed
                             ? std::max(need_reach, static_cast<Nm>(constants::feed_drop_reach.value))
                             : need_reach;
        const auto pad = std::find_if(load.pads.begin(), load.pads.end(), [&](const Item* item) {
            return item->first == item->last && (item->first == 0 || item->first + 1 == board_.rules.layers.size());
        });
        if (pad == load.pads.end()) return std::nullopt;
        double opposite = 0;
        std::vector<const Item*> far;
        for (const PourLoad& other : loads_) {
            if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
            opposite += std::abs(other.amps);
            for (const Item* item : other.drills)
                if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
        }
        if (opposite == 0) return std::nullopt;
        const Nm needs = needs_of(load.net, std::min(amps, opposite));
        const std::size_t face = (*pad)->first;
        const Layer& skin = board_.rules.layers[face];
        if (skin.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + skin.name + ", so the copper that takes a pin's current to its vias cannot be sized");
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(load.net)].net_class];
        const Nm width = std::max(width_for(amps, skin.copper, false), entry.track);
        const ViaKind& kind = via_kind(load.net);
        const std::size_t count = vias_for(amps, kind.drill);
        const Nm closest = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2, margin = landing_margin(load.net);
        const Nm widest = count > 1 ? std::max(closest, needs / static_cast<Nm>(count - 1)) : closest;
        const Box box = (*pad)->shape.bound();
        const Point from = centre_of(**pad);
        const bool tapped = std::any_of(board_.taps.begin(), board_.taps.end(), [&](const auto& tap) { return tap.second == (*pad)->owner; });
        const Nm sense_gap = entry.clearance + (board_.rules.least_track + 1) / 2;
        const int self = static_cast<int>(rail_of_.at(load.net));
        const std::int64_t first_column = std::max<std::int64_t>(0, (box.x0 - reach - grid_.origin.x) / grid_.cell), last_column = std::min(grid_.columns - 1, (box.x1 + reach - grid_.origin.x) / grid_.cell);
        const std::int64_t first_row = std::max<std::int64_t>(0, (box.y0 - reach - grid_.origin.y) / grid_.cell), last_row = std::min(grid_.rows - 1, (box.y1 + reach - grid_.origin.y) / grid_.cell);
        if (trace != nullptr) {
            trace->first_row = std::max<std::int64_t>(0, first_row - 1);
            trace->last_row = std::min(grid_.rows - 1, last_row + 1);
            trace->first_column = std::max<std::int64_t>(0, first_column - 1);
            trace->last_column = std::min(grid_.columns - 1, last_column + 1);
            trace->mask = self_mask(owner, self, trace->first_row, trace->last_row, trace->first_column, trace->last_column);
        }
        const auto note_probe = [&](const Box& bound) {
            if (trace != nullptr) trace->probes = trace->probes ? layout::united(*trace->probes, bound) : bound;
        };
        std::vector<std::pair<Nm, std::size_t>> cells;
        const std::int64_t stride = static_cast<std::int64_t>(constants::drop_stride.value);
        for (std::int64_t row = first_row; row <= last_row; ++row)
            for (std::int64_t column = first_column; column <= last_column; ++column) {
                const std::size_t at = grid_.index(column, row);
                if (owner[at] != self) continue;
                const Nm away = apart_from(grid_.centre(column, row), box);
                if (away > reach) continue;
                if (away > 4 * grid_.cell && ((row - first_row) % stride != 0 || (column - first_column) % stride != 0)) continue;
                cells.emplace_back(away, at);
            }
        std::stable_sort(cells.begin(), cells.end(), [](const auto& one, const auto& other) { return one.first < other.first; });
        std::vector<Item> near = drop_items(board_, chosen);
        near.insert(near.end(), site_.held.begin(), site_.held.end());
        const std::size_t steps = static_cast<std::size_t>((widest - closest) / grid_.cell);
        const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
        const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
        std::optional<PinDrop> best;
        const std::size_t limit = static_cast<std::size_t>(constants::drop_trials.value);
        const Nm half_w = (box.x1 - box.x0) / 2, half_h = (box.y1 - box.y0) / 2;
        const Nm max_ray = reach + std::max(box.x1 - box.x0, box.y1 - box.y0);
        bool inset_differed = false;
        const auto measure_vias_at = [&](Point anchor_via, const std::vector<Point>& vias) -> Nm {
            std::vector<const Item*> sources;
            Box hull{anchor_via.x, anchor_via.y, anchor_via.x, anchor_via.y};
            for (const Point spot : vias) {
                made.push_back(via(board_, load.net, spot));
                sources.push_back(&made.back());
                hull = layout::united(hull, Box{spot.x, spot.y, spot.x, spot.y});
            }
            const std::vector<std::size_t> under = islands.under(via(board_, load.net, anchor_via));
            const Nm out = kind.pad / 2 + depth;
            const Nm edge = static_cast<Nm>(constants::current_cell.value);
            const Box window{hull.x0 - out - edge, hull.y0 - out - edge, hull.x1 + out + edge, hull.y1 + out + edge};
            if (trace != nullptr) note_measure(*trace, islands, under, anchor_via, window);
            if (under.empty()) return -1;
            const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
            std::vector<const Item*> sinks = far;
            for (std::size_t side = 0; side < std::size(corners); ++side) {
                made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                sinks.push_back(&made.back());
            }
            return islands.width_between(under.front(), sources, sinks, needs, nullptr, &window);
        };
        const auto search_with_inset = [&](Nm vip_inset) -> std::optional<PinDrop> {
            std::map<std::pair<Nm, Nm>, char> spot_cache;
            const auto via_spot_ok = [&](Point spot) {
                const bool holds = on.holds(load.net, spot, margin, &grid);
                if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
                if (!holds) return false;
                const auto [it, fresh] = spot_cache.emplace(std::make_pair(spot.x, spot.y), char{0});
                if (!fresh) return it->second != 0;
                const Item probe = via(board_, load.net, spot);
                note_probe(probe.shape.bound());
                if (!clear_of(probe, near)) return false;
                if (!fits(load.net, spot, vip_inset)) {
                    if (vip_inset > 0 && fits(load.net, spot, 0)) inset_differed = true;
                    return false;
                }
                it->second = 1;
                return true;
            };
            const auto measure_vias = [&](Point start, const std::vector<Point>& vias) -> Nm {
                return measure_vias_at(vias.empty() ? start : vias.front(), vias);
            };
            const auto build_feeder_ok = [&](const std::vector<Point>& prefix, Point last_via, std::vector<Point>& path, std::vector<Nm>& widths) {
                std::vector<Point> raw = prefix;
                raw.push_back(last_via);
                const std::vector<Point> simplified = simplify_path(raw);
                std::vector<Item> feeders;
                if (!build_feeder_segments(board_, world_, load.net, face, box, width, entry.track, grid_.cell, simplified, {},
                                           [&](const Item& seg) {
                                               note_probe(seg.shape.bound());
                                               return clear_of(seg, near);
                                           },
                                           path, widths, feeders))
                    return false;
                if (tapped) {
                    const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                    const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                        return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                    });
                    if (!sense_open) return false;
                }
                return true;
            };
            const auto evaluate_drop = [&](Point start, Point anchor, Nm step_x, Nm step_y, const std::vector<Point>& prefix) -> std::optional<PinDrop> {
                std::vector<Point> vias;
                vias.reserve(count);
                for (std::size_t step = 0; step < count; ++step) {
                    const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                    if (!via_spot_ok(spot)) return std::nullopt;
                    vias.push_back(spot);
                }
                std::vector<Point> path;
                std::vector<Nm> widths;
                if (!build_feeder_ok(prefix, vias.back(), path, widths)) return std::nullopt;
                const Nm has = measure_vias(start, vias);
                if (has < 0) return std::nullopt;
                return PinDrop{load.net, (*pad)->owner, face, anchor, width, needs, has, std::move(vias), std::move(path), std::move(widths)};
            };
            const auto search_spread = [&](const auto& make_at, bool& legal_found) -> std::optional<PinDrop> {
                for (std::size_t spread = steps + 1; spread-- > 0;) {
                    const std::optional<PinDrop> line = make_at(spread, closest + static_cast<Nm>(spread) * grid_.cell);
                    if (!line) continue;
                    legal_found = true;
                    if (!best || line->has > best->has) best = line;
                    if (line->has < needs) break;
                    std::size_t low = 0, high = spread;
                    std::optional<PinDrop> kept = line;
                    while (low < high) {
                        const std::size_t mid = low + (high - low) / 2;
                        const std::optional<PinDrop> closer = make_at(mid, closest + static_cast<Nm>(mid) * grid_.cell);
                        if (closer && closer->has >= needs) {
                            kept = closer;
                            high = mid;
                        } else {
                            low = mid + 1;
                        }
                    }
                    return kept;
                }
                return std::nullopt;
            };
            for (const bool diagonal : {false, true}) {
                const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
                struct RaySpot {
                    Nm away = 0;
                    Point start;
                    Point anchor;
                    int ux = 0, uy = 0;
                };
                std::vector<RaySpot> ray_spots;
                for (const auto& [ux, uy] : dirs) {
                    Point anchor = from;
                    if (tapped) {
                        if (!diagonal) {
                            anchor = {std::clamp(from.x + static_cast<Nm>(ux) * half_w, box.x0, box.x1), std::clamp(from.y + static_cast<Nm>(uy) * half_h, box.y0, box.y1)};
                        } else {
                            const Nm shift = std::min(half_w, half_h);
                            anchor = {from.x + static_cast<Nm>(ux) * shift, from.y + static_cast<Nm>(uy) * shift};
                        }
                    }
                    for (Nm dist = grid_.cell; dist <= max_ray; dist += grid_.cell) {
                        const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                        const Point start{from.x + static_cast<Nm>(ux) * delta, from.y + static_cast<Nm>(uy) * delta};
                        const Nm away = apart_from(start, box);
                        if (away > reach) break;
                        if (static_cast<__int128>(start.x - anchor.x) * ux + static_cast<__int128>(start.y - anchor.y) * uy < 0) continue;
                        if (start.x < grid_.origin.x || start.y < grid_.origin.y) continue;
                        const std::int64_t col = (start.x - grid_.origin.x) / grid_.cell, row = (start.y - grid_.origin.y) / grid_.cell;
                        if (!grid_.inside(col, row) || owner[grid_.index(col, row)] != self) continue;
                        ray_spots.push_back({away, start, anchor, ux, uy});
                    }
                }
                std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& one, const RaySpot& other) { return one.away < other.away; });
                std::vector<Point> tried_starts;
                for (const RaySpot& spot : ray_spots) {
                    if (tried_starts.size() >= limit) break;
                    if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                    if (!via_spot_ok(spot.start)) continue;
                    bool legal_found = false;
                    const std::vector<Point> prefix{spot.anchor, spot.start};
                    if (std::optional<PinDrop> kept = search_spread(
                            [&](std::size_t, Nm pitch) {
                                const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                                return evaluate_drop(spot.start, spot.anchor, step_x, step_y, prefix);
                            },
                            legal_found))
                        return kept;
                    if (legal_found) tried_starts.push_back(spot.start);
                }
            }
            std::vector<Point> tried_starts;
            for (const auto& [away, at] : cells) {
                if (tried_starts.size() >= limit) break;
                const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                const Nm dx = start.x - from.x, dy = start.y - from.y;
                if (dx == 0 && dy == 0) continue;
                if (!via_spot_ok(start)) continue;
                Point anchor = from;
                if (tapped) {
                    if (std::abs(dx) > std::abs(dy)) anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                    else if (std::abs(dy) > std::abs(dx)) anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                    else {
                        const Nm shift = std::min(half_w, half_h);
                        anchor = {from.x + (dx > 0 ? shift : -shift), from.y + (dy > 0 ? shift : -shift)};
                    }
                }
                const Nm ex = start.x - anchor.x, ey = start.y - anchor.y;
                const Nm ax = std::abs(ex), ay = std::abs(ey);
                std::vector<std::vector<Point>> prefixes;
                if (ax == 0 || ay == 0 || ax == ay) {
                    prefixes.push_back({anchor, start});
                } else {
                    const Nm diag = std::min(ax, ay);
                    const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                    prefixes.push_back({anchor, {anchor.x + sx * diag, anchor.y + sy * diag}, start});
                    const Point card_elbow = ax > ay ? Point{anchor.x + sx * (ax - diag), anchor.y} : Point{anchor.x, anchor.y + sy * (ay - diag)};
                    prefixes.push_back({anchor, card_elbow, start});
                }
                bool legal_found = false;
                for (const bool diagonal : {false, true}) {
                    std::vector<std::pair<int, int>> ordered_dirs;
                    for (const auto& dir : (diagonal ? diagonal_dirs : cardinal_dirs)) ordered_dirs.push_back(dir);
                    std::stable_sort(ordered_dirs.begin(), ordered_dirs.end(), [&](const auto& a, const auto& b) {
                        return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey > static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                    });
                    for (const auto& dir : ordered_dirs) {
                        std::vector<int> spread_state(steps + 1, -1);
                        std::vector<Nm> spread_has(steps + 1, -1);
                        std::vector<std::vector<Point>> spread_vias(steps + 1);
                        for (const std::vector<Point>& prefix : prefixes) {
                            if (std::optional<PinDrop> kept = search_spread(
                                    [&](std::size_t spread_idx, Nm pitch) -> std::optional<PinDrop> {
                                        if (spread_state[spread_idx] == 0) return std::nullopt;
                                        if (spread_state[spread_idx] < 0) {
                                            const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                            std::vector<Point> vias;
                                            vias.reserve(count);
                                            vias.push_back(start);
                                            bool ok = true;
                                            for (std::size_t step = 1; step < count; ++step) {
                                                const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                                                if (!via_spot_ok(spot)) {
                                                    ok = false;
                                                    break;
                                                }
                                                vias.push_back(spot);
                                            }
                                            if (!ok) {
                                                spread_state[spread_idx] = 0;
                                                return std::nullopt;
                                            }
                                            spread_vias[spread_idx] = std::move(vias);
                                            spread_state[spread_idx] = 1;
                                        }
                                        const std::vector<Point>& vias = spread_vias[spread_idx];
                                        std::vector<Point> path;
                                        std::vector<Nm> widths;
                                        if (!build_feeder_ok(prefix, vias.back(), path, widths)) return std::nullopt;
                                        if (spread_state[spread_idx] < 2) {
                                            spread_has[spread_idx] = measure_vias(start, vias);
                                            spread_state[spread_idx] = 2;
                                        }
                                        const Nm has = spread_has[spread_idx];
                                        if (has < 0) return std::nullopt;
                                        return PinDrop{load.net, (*pad)->owner, face, anchor, width, needs, has, vias, std::move(path), std::move(widths)};
                                    },
                                    legal_found))
                                return kept;
                        }
                    }
                }
                if (legal_found) tried_starts.push_back(start);
            }
            const auto line_at = [&](Point start, double across, double down, double length, Nm pitch) -> std::optional<PinDrop> {
                Nm step_x = static_cast<Nm>(std::llround(static_cast<double>(pitch) * across / length)), step_y = static_cast<Nm>(std::llround(static_cast<double>(pitch) * down / length));
                while (static_cast<__int128>(step_x) * step_x + static_cast<__int128>(step_y) * step_y < static_cast<__int128>(pitch) * pitch) {
                    if (std::abs(step_x) >= std::abs(step_y)) step_x += step_x < 0 ? -1 : 1;
                    else step_y += step_y < 0 ? -1 : 1;
                }
                Point anchor = from;
                if (tapped) {
                    const Nm shift_x = static_cast<Nm>(std::llround(static_cast<double>(half_w) * across / length));
                    const Nm shift_y = static_cast<Nm>(std::llround(static_cast<double>(half_h) * down / length));
                    anchor = {std::clamp(from.x + shift_x, box.x0, box.x1), std::clamp(from.y + shift_y, box.y0, box.y1)};
                }
                return evaluate_drop(start, anchor, step_x, step_y, {anchor});
            };
            tried_starts.clear();
            for (const auto& [away, at] : cells) {
                if (tried_starts.size() >= limit) break;
                const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                const double across = static_cast<double>(start.x - from.x), down = static_cast<double>(start.y - from.y), length = std::hypot(across, down);
                if (length == 0) continue;
                if (!via_spot_ok(start)) continue;
                bool legal_found = false;
                if (std::optional<PinDrop> kept = search_spread([&](std::size_t, Nm pitch) { return line_at(start, across, down, length, pitch); }, legal_found)) return kept;
                if (legal_found) tried_starts.push_back(start);
            }
            if (!best && primary_feed && !cells.empty() &&
                *pad >= board_.fixed.data() && *pad < board_.fixed.data() + board_.fixed.size()) {
                const std::size_t pad_id = static_cast<std::size_t>(*pad - board_.fixed.data());
                struct RoutedCand {
                    Nm has = -1;
                    Nm away = 0;
                    std::vector<Point> vias;
                };
                std::vector<RoutedCand> routed_cands;
                tried_starts.clear();
                std::size_t sufficient_starts = 0;
                for (const auto& [away, at] : cells) {
                    if (sufficient_starts >= limit || tried_starts.size() >= 2 * limit) break;
                    const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
                    if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                    if (!via_spot_ok(start)) continue;
                    const Nm ex = start.x - from.x, ey = start.y - from.y;
                    std::vector<std::pair<int, int>> all_dirs;
                    for (const auto& d : cardinal_dirs) all_dirs.push_back(d);
                    for (const auto& d : diagonal_dirs) all_dirs.push_back(d);
                    std::stable_sort(all_dirs.begin(), all_dirs.end(), [&](const auto& a, const auto& b) {
                        return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey >
                               static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                    });
                    for (const auto& dir : all_dirs) {
                        const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, closest);
                        std::vector<Point> vias;
                        vias.reserve(count);
                        vias.push_back(start);
                        bool ok = true;
                        for (std::size_t step = 1; step < count; ++step) {
                            const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                            if (!via_spot_ok(spot)) {
                                ok = false;
                                break;
                            }
                            vias.push_back(spot);
                        }
                        if (!ok) continue;
                        const Nm has = measure_vias(start, vias);
                        if (has < 0) continue;
                        tried_starts.push_back(start);
                        if (has >= needs) ++sufficient_starts;
                        routed_cands.push_back({has, away, std::move(vias)});
                        break;
                    }
                }
                std::stable_sort(routed_cands.begin(), routed_cands.end(), [&](const RoutedCand& a, const RoutedCand& b) {
                    const bool a_ok = a.has >= needs, b_ok = b.has >= needs;
                    if (a_ok != b_ok) return a_ok;
                    if (a_ok && a.away != b.away) return a.away < b.away;
                    if (a.has != b.has) return a.has > b.has;
                    return a.away < b.away;
                });
                const std::size_t max_routed = std::min(routed_cands.size(), static_cast<std::size_t>(feed_routed_drop_trials.value));
                for (std::size_t r_idx = 0; r_idx < max_routed; ++r_idx) {
                    const RoutedCand& rc = routed_cands[r_idx];
                    bool placed_rc = false;
                    for (const bool narrow_try : {false, true}) {
                        if (placed_rc) break;
                        for (const bool to_front : {true, false}) {
                            if (!to_front && rc.vias.size() <= 1) continue;
                            const Point target_pt = to_front ? rc.vias.front() : rc.vias.back();
                            const Point bus_end = to_front ? rc.vias.back() : rc.vias.front();
                            SearchSetup fsetup;
                            fsetup.surface = true;
                            fsetup.off_plane = true;
                            fsetup.amps = amps;
                            fsetup.narrowest = narrow_try;
                            fsetup.budget = static_cast<std::size_t>(feed_routed_drop_budget.value);
                            const SearchResult routed = find_path_to(world_, fsetup, load.net, {pad_id}, target_pt, face);
                            if (!routed.path || routed.path->vias != 0 || routed.path->items.empty() || routed.path->length > static_cast<double>(reach))
                                continue;
                            std::vector<Point> pts;
                            std::vector<Nm> widths;
                            std::vector<Item> feeders;
                            bool valid = true;
                            for (const Item& raw_seg : routed.path->items) {
                                if (raw_seg.kind != ItemKind::track || raw_seg.first != face || raw_seg.last != face || raw_seg.shape.count < 2) {
                                    valid = false;
                                    break;
                                }
                                Point a = raw_seg.shape.core[0], b = raw_seg.shape.core[1];
                                if (a == b) continue;
                                if (pts.empty()) {
                                    pts.push_back(a);
                                    pts.push_back(b);
                                } else if (pts.back() == a) {
                                    pts.push_back(b);
                                } else if (pts.back() == b) {
                                    std::swap(a, b);
                                    pts.push_back(b);
                                } else if (pts.size() == 2 && pts.front() == a) {
                                    std::swap(pts[0], pts[1]);
                                    pts.push_back(b);
                                } else if (pts.size() == 2 && pts.front() == b) {
                                    std::swap(pts[0], pts[1]);
                                    pts.push_back(a);
                                } else {
                                    valid = false;
                                    break;
                                }
                                const Nm seg_w = 2 * raw_seg.shape.radius;
                                Item seg{ItemKind::track, load.net, face, face, capsule(pts[pts.size() - 2], pts.back(), raw_seg.shape.radius), 0, {}, 0};
                                note_probe(seg.shape.bound());
                                if (!schgen::route::within(seg.shape, board_.outline, board_.rules.edge_clearance) || !world_.conflicts(seg).empty() ||
                                    !clear_of(seg, near) || seg_w < carry_width(board_, seg, amps)) {
                                    valid = false;
                                    break;
                                }
                                widths.push_back(seg_w);
                                feeders.push_back(std::move(seg));
                            }
                            if (valid && pts.size() == 2 && pts.front() == target_pt && pts.back() != target_pt)
                                std::swap(pts[0], pts[1]);
                            if (!valid || pts.size() < 2 || pts.back() != target_pt || feeders.empty()) continue;
                            if (rc.vias.size() > 1) {
                                const bool all_vias_touched = std::all_of(rc.vias.begin(), rc.vias.end(), [&](Point vp) {
                                    return std::any_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return touching(seg.shape, disc(vp, 0)); });
                                });
                                if (!all_vias_touched) {
                                    const Point prev_pt = pts[pts.size() - 2];
                                    const __int128 in_x = static_cast<__int128>(target_pt.x) - prev_pt.x;
                                    const __int128 in_y = static_cast<__int128>(target_pt.y) - prev_pt.y;
                                    const __int128 bx = static_cast<__int128>(bus_end.x) - target_pt.x;
                                    const __int128 by = static_cast<__int128>(bus_end.y) - target_pt.y;
                                    if (in_x * bx + in_y * by < 0) continue;
                                    bool bus_ok = false;
                                    const Nm tail_w = 2 * feeders.back().shape.radius;
                                    for (const Nm try_w : {width, tail_w}) {
                                        Item bus_seg{ItemKind::track, load.net, face, face, capsule(target_pt, bus_end, (try_w + 1) / 2), 0, {}, 0};
                                        note_probe(bus_seg.shape.bound());
                                        if (schgen::route::within(bus_seg.shape, board_.outline, board_.rules.edge_clearance) &&
                                            world_.conflicts(bus_seg).empty() && clear_of(bus_seg, near) &&
                                            try_w >= carry_width(board_, bus_seg, amps)) {
                                            pts.push_back(bus_end);
                                            widths.push_back(try_w);
                                            feeders.push_back(std::move(bus_seg));
                                            bus_ok = true;
                                            break;
                                        }
                                        if (try_w == tail_w) break;
                                    }
                                    if (!bus_ok) continue;
                                }
                            }
                            if (tapped) {
                                const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                                const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                                    return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                                });
                                if (!sense_open) continue;
                            }
                            PinDrop made_drop{load.net, (*pad)->owner, face, pts.front(), width, needs, rc.has, rc.vias, std::move(pts), std::move(widths)};
                            if (rc.has >= needs) return made_drop;
                            if (!best || made_drop.has > best->has) best = std::move(made_drop);
                            placed_rc = true;
                            break;
                        }
                    }
                }
            }
            return std::nullopt;
        };
        const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
        const Nm max_bloat = static_cast<Nm>(vip_inset_max_bloat.value);
        const auto pick_same_face = [&]() -> std::optional<PinDrop> {
            std::optional<PinDrop> kept_inset = search_with_inset(vip_inset_nm);
            if (kept_inset && (!inset_differed || spacing(from, kept_inset->vias.back()) <= max_bloat)) return kept_inset;
            if (!kept_inset && !inset_differed) return best;
            std::optional<PinDrop> kept_zero = search_with_inset(0);
            if (kept_inset && kept_zero) {
                const Nm span_inset = spacing(from, kept_inset->vias.back());
                const Nm span_zero = spacing(from, kept_zero->vias.back());
                if (span_inset <= span_zero + max_bloat) return kept_inset;
                return kept_zero;
            }
            if (kept_inset) return kept_inset;
            if (kept_zero) return kept_zero;
            return best;
        };
        std::optional<PinDrop> same_face = pick_same_face();
        if (same_face && same_face->has >= needs) return same_face;
        if (count > 1 && board_.rules.layers.size() >= 2) {
            const auto opp_spot_ok = [&](Point spot, Nm vip_inset) {
                const bool holds = on.holds(load.net, spot, margin, &grid);
                if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
                if (!holds) return false;
                const Item probe = via(board_, load.net, spot);
                note_probe(probe.shape.bound());
                if (!clear_of(probe, near)) return false;
                return fits(load.net, spot, vip_inset);
            };
            const auto opp_pour_ok = [&](Point spot) {
                const bool holds = on.holds(load.net, spot, margin, &grid);
                if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
                return holds;
            };
            const auto opp_measure = [&](const std::vector<Point>& vias, Point anchor_via) -> Nm {
                return measure_vias_at(anchor_via, vias);
            };
            const std::vector<Point> empty_drills;
            for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                const OppFaceHandoffInput opp_in{board_, world_, load.net, **pad, amps, needs, reach, grid_.cell, vip_inset, tapped, near, empty_drills, opp_spot_ok, opp_pour_ok, opp_pour_ok, opp_measure, {}, note_probe};
                if (std::optional<PinDrop> opp = find_opposite_face_drop(opp_in)) {
                    if (opp->has >= needs && (!same_face || opp->has > same_face->has)) return opp;
                }
                if (vip_inset == 0) break;
            }
        }
        return same_face;
    }

    void seat() {
        seat_of_.assign(cells_, unowned);
        for (const Item& item : board_.fixed)
            if (item.kind == ItemKind::pad) ++pads_of_[item.owner];
        struct PendingSeat {
            std::size_t rail_index = 0;
            std::size_t seat_index = 0;
            std::int64_t column = 0;
            std::int64_t row = 0;
            int tier = 0;
            double magnitude = 0;
        };
        std::vector<PendingSeat> pending;
        std::vector<std::size_t> feed_counts(rails_.size(), 0), draw_counts(rails_.size(), 0);
        const double anchor_floor = constants::feed_anchor_amps.value;
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            Rail& rail = rails_[index];
            rail.sensed.assign(cells_, 0);
            const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(rail.net)].net_class];
            const Nm clear = board_.rules.vias[entry.via].pad + 2 * entry.clearance + grid_.cell + static_cast<Nm>(constants::mask_dam_gap.value);
            for (const Item& item : board_.fixed) {
                if (item.kind != ItemKind::pad || item.net != rail.net || board_.taps.count(item.owner) == 0) continue;
                const Box bound = item.shape.bound();
                for (std::int64_t row = (bound.y0 - clear - grid_.origin.y) / grid_.cell; row <= (bound.y1 + clear - grid_.origin.y) / grid_.cell; ++row)
                    for (std::int64_t column = (bound.x0 - clear - grid_.origin.x) / grid_.cell; column <= (bound.x1 + clear - grid_.origin.x) / grid_.cell; ++column)
                        if (grid_.inside(column, row)) rail.sensed[grid_.index(column, row)] = 1;
            }
            for (const Item& item : board_.fixed) {
                if (item.kind != ItemKind::pad || item.net != rail.net) continue;
                const Point centre = centre_of(item);
                const std::int64_t column = (centre.x - grid_.origin.x) / grid_.cell, row = (centre.y - grid_.origin.y) / grid_.cell;
                const auto stated = board_.pin_current.find(item.owner);
                Seat seat{0, item.owner, false, stated == board_.pin_current.end() ? 0 : stated->second / static_cast<double>(pads_of_[item.owner]), board_.taps.count(item.owner) != 0,
                          grid_.index(std::clamp<std::int64_t>(column, 0, grid_.columns - 1), std::clamp<std::int64_t>(row, 0, grid_.rows - 1))};
                const std::size_t seat_index = rail.seats.size();
                if (!seat.senses) {
                    if (seat.amps >= anchor_floor) ++feed_counts[index];
                    else if (-seat.amps >= anchor_floor) ++draw_counts[index];
                    pending.push_back({index, seat_index, column, row, 0, std::abs(seat.amps)});
                }
                rail.seats.push_back(std::move(seat));
            }
        }
        for (PendingSeat& entry : pending) {
            const Seat& seat = rails_[entry.rail_index].seats[entry.seat_index];
            if (seat.amps >= anchor_floor) entry.tier = feed_counts[entry.rail_index] == 1 ? (2 + 2) : (2 + 1);
            else if (-seat.amps >= anchor_floor) entry.tier = draw_counts[entry.rail_index] == 1 ? 2 : 1;
        }
        std::stable_sort(pending.begin(), pending.end(), [](const PendingSeat& a, const PendingSeat& b) {
            const bool a_anchor = a.tier > 0;
            const bool b_anchor = b.tier > 0;
            if (a_anchor != b_anchor) return a_anchor;
            if (a_anchor && a.magnitude != b.magnitude) return a.magnitude > b.magnitude;
            if (a_anchor && a.tier != b.tier) return a.tier > b.tier;
            return false;
        });
        for (const PendingSeat& entry : pending) {
            Rail& rail = rails_[entry.rail_index];
            Seat& seat = rail.seats[entry.seat_index];
            const int self = static_cast<int>(entry.rail_index);
            for (std::int64_t ring = 0; ring <= static_cast<std::int64_t>(constants::power_seek.value) && !seat.seated; ++ring)
                for (std::int64_t down = -ring; down <= ring && !seat.seated; ++down)
                    for (std::int64_t across = -ring; across <= ring && !seat.seated; ++across) {
                        if (std::max(std::abs(down), std::abs(across)) != ring || !grid_.inside(entry.column + across, entry.row + down)) continue;
                        const std::size_t at = grid_.index(entry.column + across, entry.row + down);
                        bool clear = bare(rail, at);
                        around(at, [&](std::size_t beside) { clear = clear && (seat_of_[beside] == unowned || seat_of_[beside] == self); });
                        if (!clear) continue;
                        seat.cell = at;
                        seat.seated = true;
                    }
            if (seat.seated) seat_of_[seat.cell] = self;
        }
    }

    void open_up() {
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            Rail& rail = rails_[index];
            const int self = static_cast<int>(index);
            rail.open.assign(cells_, 0);
            rail.roomy.assign(cells_, 0);
            rail.wanted.assign(cells_, 0);
            rail.flags.assign(cells_, 0);
            rail.wanted_cells.clear();
            for (std::size_t at = 0; at < cells_; ++at) {
                bool clear = bare(rail, at);
                if (clear) around(at, [&](std::size_t beside) { clear = clear && (seat_of_[beside] == unowned || seat_of_[beside] == self); });
                rail.open[at] = clear;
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

    void widen(Rail& rail) {
        const std::int64_t cols = grid_.columns, rows = grid_.rows;
        const std::int64_t inf = cols + rows + 1;
        rail.clearance.assign(cells_, inf);
        for (std::int64_t row = 0; row < rows; ++row)
            for (std::int64_t col = 0; col < cols; ++col) {
                const std::size_t at = grid_.index(col, row);
                if (!rail.open[at]) {
                    rail.clearance[at] = 0;
                    continue;
                }
                std::int64_t best = std::min({col + 1, cols - col, row + 1, rows - row});
                if (col > 0) best = std::min(best, rail.clearance[grid_.index(col - 1, row)] + 1);
                if (row > 0) best = std::min(best, rail.clearance[grid_.index(col, row - 1)] + 1);
                if (col > 0 && row > 0) best = std::min(best, rail.clearance[grid_.index(col - 1, row - 1)] + 1);
                if (col + 1 < cols && row > 0) best = std::min(best, rail.clearance[grid_.index(col + 1, row - 1)] + 1);
                rail.clearance[at] = best;
            }
        for (std::int64_t row = rows - 1; row >= 0; --row)
            for (std::int64_t col = cols - 1; col >= 0; --col) {
                const std::size_t at = grid_.index(col, row);
                std::int64_t best = rail.clearance[at];
                if (col + 1 < cols) best = std::min(best, rail.clearance[grid_.index(col + 1, row)] + 1);
                if (row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col, row + 1)] + 1);
                if (col + 1 < cols && row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col + 1, row + 1)] + 1);
                if (col > 0 && row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col - 1, row + 1)] + 1);
                rail.clearance[at] = best;
            }
        rail.roomy.assign(cells_, 0);
        rail.broad.assign(cells_, 0);
        const std::uint8_t keep_mask = static_cast<std::uint8_t>(~(flag_roomy | flag_broad));
        for (std::size_t at = 0; at < cells_; ++at) {
            std::uint8_t f = static_cast<std::uint8_t>(rail.flags[at] & keep_mask);
            if (rail.clearance[at] > least_) {
                rail.roomy[at] = 1;
                f = static_cast<std::uint8_t>(f | flag_roomy);
            }
            if (rail.clearance[at] > rail.trunk) {
                rail.broad[at] = 1;
                f = static_cast<std::uint8_t>(f | flag_broad);
            }
            rail.flags[at] = f;
        }
    }

    bool inner() const { return layer_ > 0 && layer_ + 1 < board_.rules.layers.size(); }

    double share_of(int net) const {
        const auto found = shares_.find(net);
        if (found == shares_.end() || found->second >= 1.0) return 1.0;
        return std::max(0.0, found->second);
    }

    Nm needs_of(int net, double amps) const {
        const Nm full = width_for(amps, board_.rules.layers[layer_].copper, inner());
        if (full <= 0) return 0;
        const double share = share_of(net);
        if (share >= 1.0) return full;
        return static_cast<Nm>(std::ceil(static_cast<double>(full) * share));
    }

    std::int64_t girth_for(int net, double amps) const {
        const Nm needed = needs_of(net, amps);
        if (needed == 0) return least_;
        const Nm coarse = static_cast<Nm>(constants::current_cell.value);
        const Nm quantized = needed > 0 ? ((needed + coarse - 1) / coarse) * coarse : 0;
        const Nm target = quantized + loss_;
        return std::max<std::int64_t>(least_, ((target + grid_.cell - 1) / grid_.cell) / 2);
    }

    const ViaKind& via_kind(int net) const { return board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].via]; }

    Nm landing_margin(int net) const { return via_kind(net).pad / 2 + board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].clearance; }

    std::int64_t pad_halo_for(int net) const {
        const Nm margin = landing_margin(net) + grid_.cell / 2;
        return std::max<std::int64_t>(least_, (margin + grid_.cell - 1) / grid_.cell);
    }

    void gather() {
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

    bool fits(int net, Point at, Nm vip_inset = 0) const { return lands(world_, site_.surface_pads, rules_, net, at, true, vip_inset); }

    std::vector<Spot> far_spots(const PourLoad& load, int self, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, Nm max_distance = 0) const {
        Box box = load.pads.front()->shape.bound();
        for (const Item* pad : load.pads) box = layout::united(box, pad->shape.bound());
        std::vector<std::pair<Nm, std::size_t>> cells;
        for (std::size_t at = 0; at < cells_; ++at) {
            if (owner[at] != self) continue;
            const Nm away = apart_from(grid_.centre(grid_.column_of(at), grid_.row_of(at)), box);
            if (max_distance > 0 && away > max_distance) continue;
            cells.emplace_back(away, at);
        }
        std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const Nm margin = landing_margin(load.net);
        for (const auto& [distance, at] : cells) {
            const Point first = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (!on.holds(load.net, first, margin, &grid) || !fits(load.net, first)) continue;
            const ViaKind& kind = via_kind(load.net);
            const Nm step = static_cast<Nm>(constants::current_cell.value);
            const Nm reach = static_cast<Nm>(vias_for(std::abs(load.amps), kind.drill)) * (kind.drill + board_.rules.hole_spacing);
            std::vector<Spot> spots;
            for (Nm y = first.y - reach; y <= first.y + reach; y += step)
                for (Nm x = first.x - reach; x <= first.x + reach; x += step) {
                    const Point at{x, y};
                    const Nm away = apart_from(at, box);
                    if (spacing(at, first) > reach || away > distance + kind.pad + reach || !on.holds(load.net, at, margin, &grid) || !fits(load.net, at)) continue;
                    spots.emplace_back(at, away);
                }
            return spots;
        }
        return {};
    }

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

    void root_in(Rail& rail, const std::vector<int>& group, int widest) {
        bool rooted = false;
        double most = 0;
        for (const Seat& seat : rail.seats) {
            if (!seat.seated || group[seat.cell] != widest || (rooted && seat.amps <= most)) continue;
            rail.root = seat.cell;
            most = seat.amps;
            rooted = true;
        }
    }

    int best_group(const Rail& rail, const std::vector<int>& group, const std::vector<std::size_t>& held) const {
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

    void keep_widest() {
        for (Rail& rail : rails_) {
            std::vector<std::size_t> held;
            const std::vector<int> group = groups_of(rail, [&](std::size_t at) { return rail.roomy[at] || rail.wanted[at]; }, held);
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

    bool root_again(Rail& rail) {
        std::vector<std::size_t> held;
        const std::vector<int> group = groups_of(rail, [&](std::size_t at) {
            if (rail.wanted[at]) return barred(rail, at) == 0;
            if (!rail.roomy[at]) return false;
            int shut = 0;
            within(at, least_, [&](std::size_t beside) { shut += barred(rail, beside); });
            return shut == 0;
        }, held);
        if (held.empty()) return false;
        root_in(rail, group, best_group(rail, group, held));
        return true;
    }

    void lift(Rail& rail) {
        for (std::size_t at = 0; at < cells_; ++at)
            if (!rail.claimed.empty() && rail.claimed[at]) {
                --claims_[at];
                if (rail.settled) --firm_[at];
            }
        rail.centre.assign(cells_, 0);
        const std::uint8_t clear_centre = static_cast<std::uint8_t>(~flag_centre);
        for (std::uint8_t& f : rail.flags) f = static_cast<std::uint8_t>(f & clear_centre);
        rail.owned.assign(cells_, 0);
        rail.claimed.assign(cells_, 0);
        rail.heaviest = 0;
        rail.girth.assign(cells_, 0);
        rail.parent.assign(cells_, 0);
        rail.trail.clear();
    }

    int others(const Rail& rail, std::size_t at) const { return claims_[at] - (rail.claimed[at] ? 1 : 0); }
    int barred(const Rail& rail, std::size_t at) const { return rail.settled ? firm_[at] - (rail.claimed[at] ? 1 : 0) : 0; }

    void own(Rail& rail, std::size_t at) {
        if (!rail.open[at] || rail.owned[at] || barred(rail, at) > 0) return;
        rail.owned[at] = 1;
        around(at, [&](std::size_t beside) {
            if (rail.claimed[beside]) return;
            rail.claimed[beside] = 1;
            ++claims_[beside];
            if (rail.settled) ++firm_[beside];
        });
    }

    void take(Rail& rail, std::size_t centre) {
        rail.centre[centre] = 1;
        rail.flags[centre] = static_cast<std::uint8_t>(rail.flags[centre] | flag_centre);
        if (rail.wanted[centre]) own(rail, centre);
        else within(centre, least_, [&](std::size_t at) { own(rail, at); });
    }

    std::size_t reach(Rail& rail, std::size_t most) {
        if (rail.centre.empty()) lift(rail);
        if (rail.sought == 0) return 0;
        if (nodes_.size() != cells_) {
            nodes_.assign(cells_, ReachNode{});
            cost_epoch_ = 0;
            sweep_ = 0;
        }
        if (++sweep_ == 0) {
            for (ReachNode& node : nodes_) node.weight_stamp = 0;
            sweep_ = 1;
        }
        if (++cost_epoch_ == 0) {
            for (ReachNode& node : nodes_) node.cost_stamp = 0;
            cost_epoch_ = 1;
        }
        const std::uint32_t sweep = sweep_;
        const std::uint32_t cost_epoch = cost_epoch_;
        constexpr std::size_t heap_arity = side_x.size();
        const auto better = [](const ReachEntry& a, const ReachEntry& b) {
            return a.cost < b.cost || (a.cost == b.cost && a.cell < b.cell);
        };
        open_.clear();
        const auto heap_push = [&](ReachEntry entry) {
            std::size_t i = open_.size();
            open_.push_back(entry);
            while (i > 0) {
                const std::size_t p = (i - 1) / heap_arity;
                if (!better(entry, open_[p])) break;
                open_[i] = open_[p];
                i = p;
            }
            open_[i] = entry;
        };
        const auto heap_pop = [&]() -> ReachEntry {
            const ReachEntry top = open_.front();
            const ReachEntry last = open_.back();
            open_.pop_back();
            const std::size_t n = open_.size();
            if (n > 0) {
                std::size_t i = 0;
                for (;;) {
                    const std::size_t first = i * heap_arity + 1;
                    if (first >= n) break;
                    std::size_t best = first;
                    const std::size_t end = std::min(n, first + heap_arity);
                    for (std::size_t c = first + 1; c < end; ++c)
                        if (better(open_[c], open_[best])) best = c;
                    if (!better(open_[best], last)) break;
                    open_[i] = open_[best];
                    i = best;
                }
                open_[i] = last;
            }
            return top;
        };
        if (rail.trail.empty()) {
            take(rail, rail.root);
            rail.parent[rail.root] = rail.root;
            rail.trail.push_back(rail.root);
        }
        ReachNode* const nodes = nodes_.data();
        const std::uint8_t* const flags = rail.flags.data();
        for (const std::size_t at : rail.trail) {
            nodes[at].cost_stamp = cost_epoch;
            nodes[at].cost = 0;
            heap_push({0, at});
        }
        std::size_t left = 0, joined = 0;
        for (const std::size_t cell : rail.wanted_cells)
            if ((flags[cell] & flag_centre) == 0) ++left;
        const std::int64_t cols = grid_.columns, rows = grid_.rows;
        const std::size_t ucols = static_cast<std::size_t>(cols);
        const double* const mem = memory_.data();
        const int* const claims = claims_.data();
        const int* const firm = firm_.data();
        const char* const claimed = rail.claimed.data();
        const bool settled = rail.settled;
        const double press = press_;
        const double pinch = variant_.pinch;
        const bool unit_reach = least_ == 1;
        while (!open_.empty() && left > 0 && joined < most) {
            const ReachEntry cur = heap_pop();
            const double spent = cur.cost;
            const std::size_t at = cur.cell;
            if (spent > nodes[at].cost) continue;
            if ((flags[at] & (flag_wanted | flag_centre)) == flag_wanted) {
                path_.clear();
                for (std::size_t step = at; (flags[step] & flag_centre) == 0; step = static_cast<std::size_t>(nodes[step].came)) path_.push_back(step);
                std::reverse(path_.begin(), path_.end());
                for (const std::size_t step : path_) {
                    if ((flags[step] & flag_wanted) != 0) --left;
                    take(rail, step);
                    rail.parent[step] = static_cast<std::size_t>(nodes[step].came);
                    rail.trail.push_back(step);
                    nodes[step].cost_stamp = cost_epoch;
                    nodes[step].cost = 0;
                    heap_push({0, step});
                }
                ++joined;
                continue;
            }
            const auto relax = [&](std::size_t next, std::int64_t ncol, std::int64_t nrow) {
                const std::uint8_t f = flags[next];
                const bool pin = (f & flag_wanted) != 0;
                if (!pin && (f & flag_roomy) == 0) return;
                ReachNode& dst = nodes[next];
                const double min_w = (pin || (f & flag_broad) != 0) ? 1.0 : pinch;
                const bool has_cost = dst.cost_stamp == cost_epoch;
                if (has_cost && spent + min_w >= dst.cost) return;
                if (dst.weight_stamp != sweep) {
                    double load = 0, crowd = 0;
                    int shut = 0;
                    if (pin) {
                        load = mem[next];
                        const int cl = claimed[next] ? 1 : 0;
                        crowd = static_cast<double>(claims[next] - cl);
                        if (settled) shut = firm[next] - cl;
                    } else if (unit_reach && ncol > 0 && ncol + 1 < cols && nrow > 0 && nrow + 1 < rows) {
                        const auto add_cell = [&](std::size_t idx) {
                            load += mem[idx];
                            const int cl = claimed[idx] ? 1 : 0;
                            crowd += static_cast<double>(claims[idx] - cl);
                            if (settled) shut += firm[idx] - cl;
                        };
                        const std::size_t up = next - ucols, dn = next + ucols;
                        add_cell(up - 1);
                        add_cell(up);
                        add_cell(up + 1);
                        add_cell(next - 1);
                        add_cell(next);
                        add_cell(next + 1);
                        add_cell(dn - 1);
                        add_cell(dn);
                        add_cell(dn + 1);
                    } else {
                        within(next, least_, [&](std::size_t beside) {
                            load += mem[beside];
                            const int cl = claimed[beside] ? 1 : 0;
                            crowd += static_cast<double>(claims[beside] - cl);
                            if (settled) shut += firm[beside] - cl;
                        });
                    }
                    dst.step_w = shut > 0 ? -1 : (1.0 + load) * (1.0 + press * crowd) * min_w;
                    dst.weight_stamp = sweep;
                }
                if (dst.step_w < 0.0) return;
                const double reached = spent + dst.step_w;
                if (has_cost && reached >= dst.cost) return;
                dst.cost_stamp = cost_epoch;
                dst.cost = reached;
                dst.came = static_cast<std::uint32_t>(at);
                heap_push({reached, next});
            };
            const std::int64_t col = static_cast<std::int64_t>(at) % cols;
            const std::int64_t row = static_cast<std::int64_t>(at) / cols;
            if (col + 1 < cols) relax(at + 1, col + 1, row);
            if (row + 1 < rows) relax(at + ucols, col, row + 1);
            if (col > 0) relax(at - 1, col - 1, row);
            if (row > 0) relax(at - ucols, col, row - 1);
        }
        return joined;
    }

    void grow(Rail& rail) {
        reach(rail, std::numeric_limits<std::size_t>::max());
        swell(rail);
    }

    void swell(Rail& rail) {
        if (through_.size() != cells_) {
            through_.assign(cells_, 0);
            carry_.assign(cells_, 0);
            horiz_.assign(cells_, unowned);
        }
        for (auto at = rail.trail.rbegin(); at != rail.trail.rend(); ++at) {
            through_[*at] += rail.draw[*at];
            if (!rail.wanted[*at]) carry_[*at] = std::max(carry_[*at], std::abs(through_[*at]));
            if (rail.parent[*at] == *at) continue;
            through_[rail.parent[*at]] += through_[*at];
            carry_[rail.parent[*at]] = std::max(carry_[rail.parent[*at]], std::abs(through_[*at]));
        }
        const std::int64_t cols = grid_.columns, rows = grid_.rows;
        bool widened = false;
        for (const std::size_t at : rail.trail) {
            rail.girth[at] = rail.wanted[at] && carry_[at] == 0 ? 0 : girth_for(rail.net, carry_[at]);
            rail.heaviest = std::max(rail.heaviest, carry_[at]);
            const std::int64_t g = rail.girth[at];
            if (g <= least_) continue;
            widened = true;
            const std::int64_t cx = grid_.column_of(at), cy = grid_.row_of(at);
            const std::int64_t x0 = std::max<std::int64_t>(0, cx - g), x1 = std::min<std::int64_t>(cols - 1, cx + g);
            for (std::int64_t x = x0; x <= x1; ++x) {
                const std::size_t cell = grid_.index(x, cy);
                if (g > horiz_[cell]) horiz_[cell] = g;
            }
            if (rail.clearance[at] <= g) {
                bool room = true;
                within(at, g, [&](std::size_t beside) { room = room && rail.open[beside]; });
                if (!room) tight_.push_back(at);
            }
        }
        for (const std::size_t at : rail.trail) {
            through_[at] = 0;
            carry_[at] = 0;
        }
        if (widened) {
            for (std::int64_t col = 0; col < cols; ++col) {
                std::int64_t down = unowned;
                for (std::int64_t row = 0; row < rows; ++row) {
                    const std::size_t cell = grid_.index(col, row);
                    down = std::max(down - 1, horiz_[cell]);
                    if (down >= 0) own(rail, cell);
                }
                std::int64_t up = unowned;
                for (std::int64_t row = rows - 1; row >= 0; --row) {
                    const std::size_t cell = grid_.index(col, row);
                    up = std::max(up - 1, horiz_[cell]);
                    horiz_[cell] = unowned;
                    if (up >= 0) own(rail, cell);
                }
            }
        }
        if (rail.settled) {
            const std::int64_t halo = pad_halo_for(rail.net);
            for (const std::size_t at : rail.trail)
                if (rail.wanted[at]) within(at, halo, [&](std::size_t c) { own(rail, c); });
            if (!rules_.pad_vias) {
                for (std::size_t i = 0; i < loads_.size(); ++i) {
                    if (loads_[i].net != rail.net) continue;
                    std::optional<std::size_t> best_sc;
                    Nm best_dist = 0;
                    for (const Spot& spot : landings_[i]) {
                        if (spot.first.x < grid_.origin.x || spot.first.y < grid_.origin.y) continue;
                        const std::int64_t col = (spot.first.x - grid_.origin.x) / grid_.cell;
                        const std::int64_t row = (spot.first.y - grid_.origin.y) / grid_.cell;
                        if (!grid_.inside(col, row)) continue;
                        const std::size_t sc = grid_.index(col, row);
                        if (!rail.open[sc] || barred(rail, sc) > 0) continue;
                        if (best_sc && spot.second >= best_dist) continue;
                        bool reaches_owned = false;
                        within(sc, halo, [&](std::size_t c) { reaches_owned = reaches_owned || rail.owned[c] != 0; });
                        if (!reaches_owned) continue;
                        best_sc = sc;
                        best_dist = spot.second;
                    }
                    if (best_sc) within(*best_sc, halo, [&](std::size_t c) { own(rail, c); });
                }
            }
        }
    }

    std::size_t contested() {
        std::size_t count = tight_.size();
        for (const std::size_t at : tight_) memory_[at] += constants::power_memory.value;
        tight_.clear();
        for (const Rail& rail : rails_)
            for (std::size_t at = 0; at < cells_; ++at)
                if (rail.owned[at] && others(rail, at) > 0) {
                    memory_[at] += constants::power_memory.value;
                    ++count;
                }
        return count;
    }

    PowerPlan spread() {
        std::vector<int> owner(cells_, unowned);
        for (std::size_t index = 0; index < rails_.size(); ++index)
            for (std::size_t at = 0; at < cells_; ++at)
                if (rails_[index].owned[at]) owner[at] = static_cast<int>(index);
        const auto usable = [&](int rail, std::size_t at) {
            if (!bare(rails_[static_cast<std::size_t>(rail)], at) || (owner[at] != unowned && owner[at] != rail)) return false;
            bool clear = true;
            around(at, [&](std::size_t beside) { clear = clear && (owner[beside] == unowned || owner[beside] == rail); });
            return clear;
        };
        std::vector<std::size_t> spread_order(rails_.size());
        for (std::size_t index = 0; index < spread_order.size(); ++index) spread_order[index] = index;
        std::stable_sort(spread_order.begin(), spread_order.end(), [&](std::size_t a, std::size_t b) {
            const Rail& one = rails_[a];
            const Rail& two = rails_[b];
            const bool one_heavy = one.heaviest > 0.0;
            const bool two_heavy = two.heaviest > 0.0;
            if (one_heavy != two_heavy) return one_heavy;
            if (one.trunk != two.trunk) return one.trunk > two.trunk;
            return one.sought > two.sought;
        });
        std::vector<std::vector<std::size_t>> frontiers(rails_.size());
        for (const std::size_t index : spread_order)
            for (std::size_t at = 0; at < cells_; ++at)
                if (owner[at] == static_cast<int>(index)) frontiers[index].push_back(at);
        std::vector<std::vector<std::size_t>> next_frontiers(rails_.size());
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (const std::size_t index : spread_order) {
                const int rail = static_cast<int>(index);
                std::vector<std::size_t>& cur = frontiers[index];
                std::vector<std::size_t>& nxt = next_frontiers[index];
                nxt.clear();
                for (const std::size_t at : cur) {
                    for (std::size_t side = 0; side < side_x.size(); ++side) {
                        const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                        if (!grid_.inside(column, row)) continue;
                        const std::size_t dest = grid_.index(column, row);
                        if (owner[dest] != unowned || !usable(rail, dest)) continue;
                        owner[dest] = rail;
                        nxt.push_back(dest);
                        expanded = true;
                    }
                }
                cur.swap(nxt);
            }
        }
        std::vector<std::vector<std::size_t>> necks;
        JudgeCache cache;
        PowerPlan plan = settle(owner, necks, std::nullopt, false, nullptr, nullptr, nullptr, nullptr, &cache);
        const auto lacking = [](const PowerPlan& judged) {
            Nm sum = 0;
            for (const RailReport& rail : judged.rails) sum += std::max<Nm>(0, rail.needed - rail.corridor);
            return sum;
        };
        const auto seated = [](const PowerPlan& judged) {
            std::size_t sum = 0;
            for (const RailReport& rail : judged.rails) sum += rail.joined;
            return sum;
        };
        std::vector<int> pinned_seat(cells_, unowned);
        std::vector<int> pinned_nonzero_seat(cells_, unowned);
        for (std::size_t index = 0; index < rails_.size(); ++index)
            for (const Seat& seat : rails_[index].seats)
                if (seat.seated) {
                    pinned_seat[seat.cell] = static_cast<int>(index);
                    if (std::abs(seat.amps) > 0.0) pinned_nonzero_seat[seat.cell] = static_cast<int>(index);
                }
        const auto borrow_step = [&](std::vector<int>& trial, int tight, const std::vector<int>& donors, const std::vector<char>* mask,
                                     const std::vector<int>& pinned, bool claim_free = false) {
            const auto is_donor = [&](int who) { return std::find(donors.begin(), donors.end(), who) != donors.end(); };
            std::vector<std::size_t> gained;
            for (std::size_t at = 0; at < cells_; ++at) {
                if (trial[at] != unowned || !bare(rails_[static_cast<std::size_t>(tight)], at)) continue;
                if (mask != nullptr && !(*mask)[at]) continue;
                bool mine = false, theirs = false, third = false, hits_seat = false;
                around(at, [&](std::size_t near) {
                    const int who = trial[near];
                    if (who == tight) mine = true;
                    else if (is_donor(who)) {
                        theirs = true;
                        if (pinned[near] == who) hits_seat = true;
                    } else if (who != unowned) third = true;
                });
                if (mine && !third && !hits_seat && (theirs || (claim_free && !theirs))) gained.push_back(at);
            }
            if (gained.empty()) return false;
            for (const std::size_t at : gained) trial[at] = tight;
            for (const std::size_t at : gained)
                around(at, [&](std::size_t near) {
                    if (is_donor(trial[near])) trial[near] = unowned;
                });
            return true;
        };
        const auto relief_spared = [&](const PowerPlan& judged, int tight) {
            for (std::size_t index = 0; index < plan.rails.size(); ++index)
                if (static_cast<int>(index) != tight && judged.rails[index].needed - judged.rails[index].corridor > plan.rails[index].needed - plan.rails[index].corridor) return false;
            return true;
        };
        std::vector<std::pair<int, int>> pushes;
        const std::size_t relief_rounds = variant_.relief ? static_cast<std::size_t>(constants::power_relief.value) : 0;
        const std::int64_t probe_cells = static_cast<std::int64_t>(constants::relief_probe_cells.value);
        const std::size_t local_depth = static_cast<std::size_t>(constants::relief_local_depth.value);
        const std::size_t drop_budget = static_cast<std::size_t>(constants::relief_drop_budget.value);
        const Nm shy_limit = static_cast<Nm>(relief_shy_pinch_limit.value);
        const std::size_t shy_extra = variant_.relief ? static_cast<std::size_t>(relief_shy_extra_depth.value) : 0;
        for (std::size_t round = 0; round < relief_rounds + shy_extra; ++round) {
            const std::size_t round_start = drop_misses_;
            const auto spent = [&]() { return drop_misses_ - round_start >= drop_budget; };
            int tight = unowned;
            Nm worst = 0;
            for (std::size_t index = 0; index < plan.rails.size(); ++index)
                if (plan.rails[index].needed - plan.rails[index].corridor > worst) {
                    worst = plan.rails[index].needed - plan.rails[index].corridor;
                    tight = static_cast<int>(index);
                }
            if (round >= relief_rounds && (tight == unowned || worst >= shy_limit)) break;
            if (tight != unowned) {
                const std::size_t tight_idx = static_cast<std::size_t>(tight);
                std::vector<std::size_t> focus = necks[tight_idx];
                if (focus.empty()) {
                    const Point weak = plan.rails[tight_idx].weakest;
                    const std::int64_t wc = (weak.x - grid_.origin.x) / grid_.cell, wr = (weak.y - grid_.origin.y) / grid_.cell;
                    if (grid_.inside(wc, wr)) focus.push_back(grid_.index(wc, wr));
                }
                std::vector<int> beside;
                for (const std::size_t at : focus)
                    within(at, probe_cells, [&](std::size_t near) {
                        if (owner[near] != unowned && owner[near] != tight && std::find(beside.begin(), beside.end(), owner[near]) == beside.end()) beside.push_back(owner[near]);
                    });
                if (beside.empty()) {
                    for (std::size_t at = 0; at < cells_; ++at) {
                        if (owner[at] != unowned || !bare(rails_[tight_idx], at)) continue;
                        bool mine = false;
                        around(at, [&](std::size_t near) { mine = mine || owner[near] == tight; });
                        if (!mine) continue;
                        around(at, [&](std::size_t near) {
                            if (owner[near] != unowned && owner[near] != tight && std::find(beside.begin(), beside.end(), owner[near]) == beside.end()) beside.push_back(owner[near]);
                        });
                    }
                }
                const std::int64_t needed_cells = (plan.rails[tight_idx].needed + grid_.cell - 1) / grid_.cell;
                const std::int64_t local_radius = std::max<std::int64_t>(2 * probe_cells, needed_cells);
                std::vector<int> local_beside;
                std::vector<char> seen_local(rails_.size(), 0);
                for (const std::size_t at : focus)
                    within(at, local_radius, [&](std::size_t near) {
                        const int who = owner[near];
                        if (who != unowned && who != tight && !seen_local[static_cast<std::size_t>(who)]) {
                            seen_local[static_cast<std::size_t>(who)] = 1;
                            local_beside.push_back(who);
                        }
                    });
                const auto by_donor_rank = [&](int a, int b) {
                    if (rails_[static_cast<std::size_t>(a)].trunk != rails_[static_cast<std::size_t>(b)].trunk)
                        return rails_[static_cast<std::size_t>(a)].trunk < rails_[static_cast<std::size_t>(b)].trunk;
                    return a < b;
                };
                std::stable_sort(beside.begin(), beside.end(), by_donor_rank);
                std::stable_sort(local_beside.begin(), local_beside.end(), by_donor_rank);
                if (worst >= shy_limit && local_beside.size() > 2) local_beside.resize(2);
                const std::size_t eff_local_depth = worst < shy_limit ? local_depth + shy_extra + 1 : local_depth;
                int into = unowned;
                PowerPlan best;
                std::vector<int> best_owner;
                std::vector<std::vector<std::size_t>> best_necks;
                JudgeCache best_cache;
                const std::size_t base_seated = seated(plan);
                const Nm pinch_limit = 2 * probe_cells * grid_.cell;
                const auto try_local_relief = [&]() {
                    if (focus.empty() || local_beside.empty() || eff_local_depth == 0 || plan.rails[tight_idx].corridor <= 0 || worst > pinch_limit) return;
                    std::vector<char> local_mask(cells_, 0);
                    for (const std::size_t at : focus) within(at, local_radius, [&](std::size_t near) { local_mask[near] = 1; });
                    const Nm tight_before = plan.rails[tight_idx].needed - plan.rails[tight_idx].corridor;
                    std::size_t nonzero_seated = 0;
                    for (std::size_t index = 0; index < rails_.size(); ++index)
                        for (const Seat& seat : rails_[index].seats)
                            if (!seat.senses && seat.seated && cache.settled_owner[seat.cell] == static_cast<int>(index) && std::abs(seat.amps) > 0.0)
                                ++nonzero_seated;
                    const auto only_zero_donor_unseated = [&](const PowerPlan& judged, const JudgeCache& trial_cache) {
                        if (judged.rails[tight_idx].joined < plan.rails[tight_idx].joined) return false;
                        if (trial_cache.settled_owner.size() != cells_ || cache.settled_owner.size() != cells_) return false;
                        for (std::size_t index = 0; index < rails_.size(); ++index) {
                            if (plan.rails[index].joined > 0 && judged.rails[index].joined == 0) return false;
                            const int self = static_cast<int>(index);
                            for (const Seat& seat : rails_[index].seats) {
                                if (seat.senses || !seat.seated) continue;
                                if (cache.settled_owner[seat.cell] == self && trial_cache.settled_owner[seat.cell] != self) {
                                    if (self == tight || std::abs(seat.amps) > 0.0) return false;
                                }
                            }
                        }
                        return true;
                    };
                    const auto try_local_donors = [&](const std::vector<int>& donors, const std::vector<int>& pinned, bool allow_zero_unseat, int label_donor, bool* broke_spared = nullptr) {
                        std::vector<int> trial = owner;
                        for (std::size_t step = 0; step < eff_local_depth; ++step) {
                            if (spent()) break;
                            if (!borrow_step(trial, tight, donors, &local_mask, pinned, true)) break;
                            std::vector<std::vector<std::size_t>> trial_necks;
                            JudgeCache trial_cache;
                            bool screened = false;
                            const std::size_t floor_count = allow_zero_unseat ? nonzero_seated : base_seated;
                            PowerPlan judged = settle(trial, trial_necks, floor_count, false, &screened, &plan, &necks, &cache, &trial_cache);
                            if (screened) break;
                            if (!relief_spared(judged, tight)) {
                                if (step == 0 && broke_spared != nullptr) *broke_spared = true;
                                break;
                            }
                            if (allow_zero_unseat ? !only_zero_donor_unseated(judged, trial_cache) : seated(judged) < base_seated) break;
                            const Nm tight_after = judged.rails[tight_idx].needed - judged.rails[tight_idx].corridor;
                            if (tight_after < tight_before && lacking(judged) < lacking(into == unowned ? plan : best)) {
                                into = label_donor;
                                best = std::move(judged);
                                best_owner = trial;
                                best_necks = std::move(trial_necks);
                                best_cache = std::move(trial_cache);
                                if (best.rails[tight_idx].needed == 0) break;
                            }
                        }
                    };
                    std::vector<int> multi_donors;
                    for (const int other : local_beside) {
                        if (spent()) break;
                        bool broke_spared = false;
                        try_local_donors({other}, pinned_seat, false, other, &broke_spared);
                        if (!broke_spared) multi_donors.push_back(other);
                        if (into != unowned && best.rails[tight_idx].needed == 0) break;
                    }
                    if (into == unowned && multi_donors.size() >= 2) {
                        try_local_donors(multi_donors, pinned_seat, false, multi_donors.front());
                    }
                    if (into == unowned && worst < shy_limit) {
                        std::vector<int> shy_multi_donors;
                        for (const int other : local_beside) {
                            if (spent()) break;
                            bool broke_spared = false;
                            try_local_donors({other}, pinned_nonzero_seat, true, other, &broke_spared);
                            if (!broke_spared) shy_multi_donors.push_back(other);
                            if (into != unowned && best.rails[tight_idx].needed == 0) break;
                        }
                        if (into == unowned && shy_multi_donors.size() >= 2) {
                            try_local_donors(shy_multi_donors, pinned_nonzero_seat, true, shy_multi_donors.front());
                        }
                    }
                };
                bool tried_local = false;
                if (worst < shy_limit && !focus.empty() && !local_beside.empty()) {
                    try_local_relief();
                    tried_local = true;
                }
                if (into == unowned) {
                    for (const int other : beside) {
                        if (spent()) break;
                        std::vector<int> trial = owner;
                        if (!borrow_step(trial, tight, {other}, nullptr, pinned_seat)) continue;
                        std::vector<std::vector<std::size_t>> trial_necks;
                        JudgeCache trial_cache;
                        bool screened = false;
                        PowerPlan judged = settle(trial, trial_necks, base_seated, false, &screened, &plan, &necks, &cache, &trial_cache);
                        if (screened) continue;
                        if (!relief_spared(judged, tight) || seated(judged) < base_seated || lacking(judged) >= lacking(into == unowned ? plan : best)) continue;
                        into = other;
                        best = std::move(judged);
                        best_owner = std::move(trial);
                        best_necks = std::move(trial_necks);
                        best_cache = std::move(trial_cache);
                        if (best.rails[tight_idx].needed == 0) break;
                    }
                }
                if (!tried_local && into == unowned) {
                    try_local_relief();
                }
                if (into == unowned) break;
                pushes.emplace_back(rails_[tight_idx].net, rails_[static_cast<std::size_t>(into)].net);
                owner = std::move(best_owner);
                plan = std::move(best);
                necks = std::move(best_necks);
                cache = std::move(best_cache);
                continue;
            }
            std::vector<std::size_t> stranded_rails;
            for (std::size_t index = 0; index < plan.rails.size(); ++index)
                if (!plan.rails[index].stranded.empty()) stranded_rails.push_back(index);
            if (stranded_rails.empty()) break;
            std::stable_sort(stranded_rails.begin(), stranded_rails.end(), [&](std::size_t a, std::size_t b) {
                return plan.rails[a].stranded.size() > plan.rails[b].stranded.size();
            });
            bool pushed = false;
            for (const std::size_t candidate : stranded_rails) {
                if (spent()) break;
                const int target = static_cast<int>(candidate);
                std::vector<int> beside;
                for (std::size_t at = 0; at < cells_; ++at) {
                    if (owner[at] != unowned || !bare(rails_[candidate], at)) continue;
                    bool mine = false, third = false;
                    int neighbor = unowned;
                    around(at, [&](std::size_t near) {
                        if (owner[near] == target) mine = true;
                        else if (owner[near] != unowned) {
                            if (neighbor == unowned || neighbor == owner[near]) neighbor = owner[near];
                            else third = true;
                        }
                    });
                    if (mine && neighbor != unowned && !third && std::find(beside.begin(), beside.end(), neighbor) == beside.end()) beside.push_back(neighbor);
                }
                std::sort(beside.begin(), beside.end());
                int into = unowned;
                PowerPlan best;
                std::vector<int> best_owner;
                std::vector<std::vector<std::size_t>> best_necks;
                JudgeCache best_cache;
                for (const int other : beside) {
                    if (spent()) break;
                    std::vector<std::size_t> gained;
                    for (std::size_t at = 0; at < cells_; ++at) {
                        if (owner[at] != unowned || !bare(rails_[candidate], at)) continue;
                        bool mine = false, theirs = false, third = false;
                        around(at, [&](std::size_t near) {
                            mine = mine || owner[near] == target;
                            theirs = theirs || owner[near] == other;
                            third = third || (owner[near] != unowned && owner[near] != target && owner[near] != other);
                        });
                        if (mine && theirs && !third) gained.push_back(at);
                    }
                    if (gained.empty()) continue;
                    std::vector<int> trial = owner;
                    for (const std::size_t at : gained) trial[at] = target;
                    for (const std::size_t at : gained)
                        around(at, [&](std::size_t near) {
                            if (trial[near] == other) trial[near] = unowned;
                        });
                    std::vector<std::vector<std::size_t>> trial_necks;
                    JudgeCache trial_cache;
                    bool screened = false;
                    PowerPlan judged = settle(trial, trial_necks, seated(into == unowned ? plan : best), true, &screened, &plan, &necks, &cache, &trial_cache);
                    if (screened) continue;
                    if (lacking(judged) != 0 || seated(judged) <= seated(into == unowned ? plan : best)) continue;
                    into = other;
                    best = std::move(judged);
                    best_owner = std::move(trial);
                    best_necks = std::move(trial_necks);
                    best_cache = std::move(trial_cache);
                }
                if (into == unowned) continue;
                pushes.emplace_back(rails_[candidate].net, rails_[static_cast<std::size_t>(into)].net);
                owner = std::move(best_owner);
                plan = std::move(best);
                necks = std::move(best_necks);
                cache = std::move(best_cache);
                pushed = true;
                break;
            }
            if (!pushed) break;
        }
        plan.pushes = std::move(pushes);
        return plan;
    }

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
                     JudgeCache* cache_out = nullptr) const {
        necks.assign(rails_.size(), {});
        if (solid_ > 1) {
            std::vector<char> kept(cells_, 0);
            for (std::int64_t row = 0; row + solid_ <= grid_.rows; ++row)
                for (std::int64_t column = 0; column + solid_ <= grid_.columns; ++column) {
                    const int rail = owner[grid_.index(column, row)];
                    if (rail == unowned) continue;
                    bool whole = true;
                    for (std::int64_t down = 0; down < solid_ && whole; ++down)
                        for (std::int64_t across = 0; across < solid_ && whole; ++across) whole = owner[grid_.index(column + across, row + down)] == rail;
                    if (!whole) continue;
                    for (std::int64_t down = 0; down < solid_; ++down)
                        for (std::int64_t across = 0; across < solid_; ++across) kept[grid_.index(column + across, row + down)] = 1;
                }
            for (std::size_t at = 0; at < cells_; ++at)
                if (!kept[at]) owner[at] = unowned;
        }
        std::vector<int> part(cells_, unowned);
        struct Piece {
            int rail = 0;
            std::size_t count = 0;
            std::int64_t first_row = 0, last_row = 0, first_column = 0, last_column = 0;
        };
        std::vector<Piece> pieces;
        for (std::size_t seed = 0; seed < cells_; ++seed) {
            if (owner[seed] == unowned || part[seed] != unowned) continue;
            const int id = static_cast<int>(pieces.size());
            pieces.push_back({owner[seed], 0, grid_.row_of(seed), grid_.row_of(seed), grid_.column_of(seed), grid_.column_of(seed)});
            std::deque<std::size_t> flood{seed};
            part[seed] = id;
            while (!flood.empty()) {
                const std::size_t at = flood.front();
                flood.pop_front();
                Piece& grown = pieces.back();
                ++grown.count;
                grown.first_row = std::min(grown.first_row, grid_.row_of(at));
                grown.last_row = std::max(grown.last_row, grid_.row_of(at));
                grown.first_column = std::min(grown.first_column, grid_.column_of(at));
                grown.last_column = std::max(grown.last_column, grid_.column_of(at));
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                    if (!grid_.inside(column, row)) continue;
                    const std::size_t next = grid_.index(column, row);
                    if (owner[next] != owner[seed] || part[next] != unowned) continue;
                    part[next] = id;
                    flood.push_back(next);
                }
            }
        }
        for (std::size_t at = 0; at < cells_; ++at) {
            if (owner[at] == unowned) continue;
            const Rail& rail = rails_[static_cast<std::size_t>(owner[at])];
            if (rail.sought == 0 || part[at] != part[rail.root]) owner[at] = unowned;
        }
        PowerPlan plan;
        plan.layer = layer_;
        for (const Rail& rail : rails_) {
            RailReport report;
            report.net = rail.net;
            report.pins = rail.seats.size();
            report.current = rail.heaviest;
            const int self = static_cast<int>(&rail - rails_.data());
            for (const Seat& seat : rail.seats) {
                if (!seat.senses) report.stated += std::max(seat.amps, 0.0);
                if (seat.senses) report.sensing.push_back(seat.owner);
                else if (seat.seated && owner[seat.cell] == self) ++report.joined;
                else report.stranded.push_back(seat.owner);
            }
            plan.rails.push_back(std::move(report));
        }
        if (floor && screened != nullptr) {
            std::size_t joined = 0;
            for (const RailReport& report : plan.rails) joined += report.joined;
            if (strict ? joined <= *floor : joined < *floor) {
                *screened = true;
                return plan;
            }
        }
        const bool have_base = base_plan != nullptr && base_necks != nullptr && base_cache != nullptr && base_cache->settled_owner.size() == cells_;
        std::vector<char> diff_rails(rails_.size(), 1);
        std::map<int, const std::vector<Point>*> base_outlines;
        if (have_base) {
            diff_rails.assign(rails_.size(), 0);
            bool any_diff = false;
            for (std::size_t at = 0; at < cells_; ++at) {
                const int now = owner[at], was = base_cache->settled_owner[at];
                if (now == was) continue;
                any_diff = true;
                if (now != unowned) diff_rails[static_cast<std::size_t>(now)] = 1;
                if (was != unowned) diff_rails[static_cast<std::size_t>(was)] = 1;
            }
            if (!any_diff) {
                if (cache_out != nullptr) *cache_out = *base_cache;
                plan.regions = base_plan->regions;
                plan.rails = base_plan->rails;
                plan.drops = base_plan->drops;
                plan.voids = base_plan->voids;
                necks = *base_necks;
                return plan;
            }
            for (const Region& reg : base_plan->regions) base_outlines[reg.net] = &reg.outline;
        }
        std::vector<std::size_t> order(pieces.size());
        for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return pieces[a].count > pieces[b].count; });
        for (std::size_t rank = 0; rank < order.size(); ++rank) {
            const Piece& piece = pieces[order[rank]];
            const std::size_t rail_idx = static_cast<std::size_t>(piece.rail);
            const Rail& rail = rails_[rail_idx];
            if (rail.sought == 0 || part[rail.root] != static_cast<int>(order[rank])) continue;
            std::vector<Point> outline;
            if (have_base && !diff_rails[rail_idx]) {
                const auto found = base_outlines.find(rail.net);
                if (found != base_outlines.end()) outline = *found->second;
            } else {
                outline = outline_of(grid_, part, static_cast<int>(order[rank]), piece.first_row, piece.last_row, piece.first_column, piece.last_column);
            }
            if (outline.empty()) continue;
            Region region{rail.net, std::move(outline), static_cast<int>(rank) + 1, rules_.clearance, rules_.least};
            append_sense_voids(rail, region.outline, owner, plan.voids);
            RailReport& report = plan.rails[rail_idx];
            ++report.regions;
            report.area += static_cast<double>(piece.count) * static_cast<double>(grid_.cell) * static_cast<double>(grid_.cell);
            plan.regions.push_back(std::move(region));
        }
        if (cache_out != nullptr) cache_out->settled_owner = owner;
        if (have_base && carrying_ && !base_cache->guard_ran && base_cache->called_drop.size() == loads_.size() && base_cache->phase_a_drops.size() == loads_.size() &&
            base_cache->pre_guard_failed.size() == rails_.size()) {
            if (judge_incremental(plan, owner, necks, diff_rails, *base_plan, *base_necks, *base_cache, cache_out)) return plan;
        }
        judge(plan, owner, necks, cache_out);
        return plan;
    }

    void append_sense_voids(const Rail& rail, const std::vector<Point>& outline, const std::vector<int>& owner, std::vector<Box>& voids) const {
        if (rail.sensed.empty() || outline.empty()) return;
        const bool has_senses = std::any_of(rail.seats.begin(), rail.seats.end(), [](const Seat& seat) { return seat.senses; });
        if (!has_senses) return;
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(rail.net)].net_class];
        const Nm clear = board_.rules.vias[entry.via].pad + 2 * entry.clearance + grid_.cell + static_cast<Nm>(constants::mask_dam_gap.value);
        for (const Item& item : board_.fixed) {
            if (item.kind != ItemKind::pad || item.net != rail.net || board_.taps.count(item.owner) == 0) continue;
            const Box bound = item.shape.bound();
            const std::int64_t c0 = std::max<std::int64_t>(0, (bound.x0 - clear - grid_.origin.x) / grid_.cell);
            const std::int64_t c1 = std::min<std::int64_t>(grid_.columns - 1, (bound.x1 + clear - grid_.origin.x) / grid_.cell);
            const std::int64_t r0 = std::max<std::int64_t>(0, (bound.y0 - clear - grid_.origin.y) / grid_.cell);
            const std::int64_t r1 = std::min<std::int64_t>(grid_.rows - 1, (bound.y1 + clear - grid_.origin.y) / grid_.cell);
            if (c0 > c1 || r0 > r1) continue;
            const Point pad_centre = centre_of(item);
            bool has_seed = false;
            std::int64_t sc = 0, sr = 0;
            double best_dist = std::numeric_limits<double>::max();
            for (std::int64_t r = r0; r <= r1; ++r)
                for (std::int64_t c = c0; c <= c1; ++c) {
                    const std::size_t at = grid_.index(c, r);
                    if (owner[at] != unowned || rail.sensed[at] == 0) continue;
                    const Point pt = grid_.centre(c, r);
                    if (!inside_outline(outline, pt)) continue;
                    const double d = length_of(pt, pad_centre);
                    if (!has_seed || d < best_dist) {
                        has_seed = true;
                        best_dist = d;
                        sc = c;
                        sr = r;
                    }
                }
            if (!has_seed) continue;
            const std::int64_t span_c = c1 - c0 + 1;
            const std::int64_t span_r = r1 - r0 + 1;
            std::vector<char> visited(static_cast<std::size_t>(span_c * span_r), 0);
            const auto visit_idx = [&](std::int64_t c, std::int64_t r) -> std::size_t {
                return static_cast<std::size_t>((r - r0) * span_c + (c - c0));
            };
            std::deque<std::pair<std::int64_t, std::int64_t>> queue;
            visited[visit_idx(sc, sr)] = 1;
            queue.emplace_back(sc, sr);
            std::int64_t vc0 = sc, vc1 = sc, vr0 = sr, vr1 = sr;
            while (!queue.empty()) {
                const auto [cc, cr] = queue.front();
                queue.pop_front();
                vc0 = std::min(vc0, cc);
                vc1 = std::max(vc1, cc);
                vr0 = std::min(vr0, cr);
                vr1 = std::max(vr1, cr);
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t nc = cc + side_x[side], nr = cr + side_y[side];
                    if (nc < c0 || nc > c1 || nr < r0 || nr > r1) continue;
                    const std::size_t v_idx = visit_idx(nc, nr);
                    if (visited[v_idx]) continue;
                    const std::size_t at = grid_.index(nc, nr);
                    if (owner[at] != unowned || rail.sensed[at] == 0) continue;
                    if (!inside_outline(outline, grid_.centre(nc, nr))) continue;
                    visited[v_idx] = 1;
                    queue.emplace_back(nc, nr);
                }
            }
            for (;;) {
                std::int64_t bad_c = -1, bad_r = -1;
                for (std::int64_t r = vr0; r <= vr1 && bad_c < 0; ++r)
                    for (std::int64_t c = vc0; c <= vc1; ++c)
                        if (owner[grid_.index(c, r)] != unowned) {
                            bad_c = c;
                            bad_r = r;
                            break;
                        }
                if (bad_c < 0) break;
                std::int64_t best_area = -1;
                std::int64_t next_c0 = vc0, next_c1 = vc1, next_r0 = vr0, next_r1 = vr1;
                const auto try_trim = [&](std::int64_t nc0, std::int64_t nc1, std::int64_t nr0, std::int64_t nr1) {
                    if (nc0 > sc || nc1 < sc || nr0 > sr || nr1 < sr) return;
                    const std::int64_t area = (nc1 - nc0 + 1) * (nr1 - nr0 + 1);
                    if (area > best_area) {
                        best_area = area;
                        next_c0 = nc0;
                        next_c1 = nc1;
                        next_r0 = nr0;
                        next_r1 = nr1;
                    }
                };
                if (bad_c < sc) try_trim(bad_c + 1, vc1, vr0, vr1);
                if (bad_c > sc) try_trim(vc0, bad_c - 1, vr0, vr1);
                if (bad_r < sr) try_trim(vc0, vc1, bad_r + 1, vr1);
                if (bad_r > sr) try_trim(vc0, vc1, vr0, bad_r - 1);
                if (best_area < 0) break;
                vc0 = next_c0;
                vc1 = next_c1;
                vr0 = next_r0;
                vr1 = next_r1;
            }
            const Point p0 = grid_.corner(vc0, vr0);
            const Point p1 = grid_.corner(vc1 + 1, vr1 + 1);
            const Box void_box{
                std::max(board_.outline.x0, p0.x),
                std::max(board_.outline.y0, p0.y),
                std::min(board_.outline.x1, p1.x),
                std::min(board_.outline.y1, p1.y),
            };
            if (void_box.x1 > void_box.x0 && void_box.y1 > void_box.y0 &&
                std::find(voids.begin(), voids.end(), void_box) == voids.end()) {
                voids.push_back(void_box);
            }
        }
    }

    bool judge_incremental(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, const std::vector<char>& diff_rails, const PowerPlan& base_plan,
                           const std::vector<std::vector<std::size_t>>& base_necks, const JudgeCache& base_cache, JudgeCache* cache_out) const {
        const Layer& base = board_.rules.layers[layer_];
        if (base.copper <= 0 || plan.voids != base_plan.voids) return false;
        std::vector<std::optional<Box>> region_bounds(rails_.size());
        for (const Region& reg : plan.regions) {
            if (reg.outline.empty()) continue;
            const auto found = rail_of_.find(reg.net);
            if (found == rail_of_.end()) continue;
            Box b{reg.outline.front().x, reg.outline.front().y, reg.outline.front().x, reg.outline.front().y};
            for (const Point pt : reg.outline) b = layout::united(b, Box{pt.x, pt.y, pt.x, pt.y});
            region_bounds[found->second] = region_bounds[found->second] ? layout::united(*region_bounds[found->second], b) : b;
        }
        const auto drop_bound = [&](const PinDrop& d) {
            const Nm rad = std::max(d.width, via_kind(d.net).pad) / 2;
            const Nm stub_rad = (d.pad_stub_width > 0 ? d.pad_stub_width : d.width) / 2;
            const Point seed = !d.vias.empty() ? d.vias.front() : (!d.path.empty() ? d.path.front() : d.from);
            Box b{seed.x - rad, seed.y - rad, seed.x + rad, seed.y + rad};
            for (const Point pt : d.vias) b = layout::united(b, Box{pt.x - rad, pt.y - rad, pt.x + rad, pt.y + rad});
            for (const Point pt : d.path) b = layout::united(b, Box{pt.x - rad, pt.y - rad, pt.x + rad, pt.y + rad});
            for (const auto& [pa, pb] : d.pad_stubs) {
                b = layout::united(b, Box{pa.x - stub_rad, pa.y - stub_rad, pa.x + stub_rad, pa.y + stub_rad});
                b = layout::united(b, Box{pb.x - stub_rad, pb.y - stub_rad, pb.x + stub_rad, pb.y + stub_rad});
            }
            return b;
        };
        std::vector<std::pair<std::size_t, Box>> base_drop_boxes;
        base_drop_boxes.reserve(base_plan.drops.size());
        for (const PinDrop& d : base_plan.drops) {
            const auto found = rail_of_.find(d.net);
            if (found != rail_of_.end()) base_drop_boxes.emplace_back(found->second, drop_bound(d));
        }
        const Nm carve_pad = rules_.clearance + rules_.least + grid_.cell;
        const Nm reach_pad = site_.reach + 2 * grid_.cell + gap_bound_;
        const auto touches_rail = [&](const Box& dbox, std::size_t u) {
            if (region_bounds[u] && layout::overlaps(Box{dbox.x0 - carve_pad, dbox.y0 - carve_pad, dbox.x1 + carve_pad, dbox.y1 + carve_pad}, *region_bounds[u])) return true;
            const Box rbox{dbox.x0 - reach_pad, dbox.y0 - reach_pad, dbox.x1 + reach_pad, dbox.y1 + reach_pad};
            for (std::size_t idx = 0; idx < loads_.size(); ++idx) {
                if (!base_cache.called_drop[idx]) continue;
                const auto found = rail_of_.find(loads_[idx].net);
                if (found == rail_of_.end() || found->second != u) continue;
                for (const Item* pad : loads_[idx].pads)
                    if (layout::overlaps(rbox, pad->shape.bound())) return true;
            }
            const Box gbox{dbox.x0 - gap_bound_, dbox.y0 - gap_bound_, dbox.x1 + gap_bound_, dbox.y1 + gap_bound_};
            for (const auto& [owner_rail, ubox] : base_drop_boxes)
                if (owner_rail == u && layout::overlaps(gbox, ubox)) return true;
            return false;
        };
        std::vector<char> eval_rails = diff_rails;
        std::deque<std::size_t> queue;
        for (std::size_t r = 0; r < rails_.size(); ++r)
            if (eval_rails[r]) queue.push_back(r);
        while (!queue.empty()) {
            const std::size_t e = queue.front();
            queue.pop_front();
            for (const auto& [owner_rail, dbox] : base_drop_boxes) {
                if (owner_rail != e) continue;
                for (std::size_t u = 0; u < rails_.size(); ++u)
                    if (!eval_rails[u] && touches_rail(dbox, u)) {
                        eval_rails[u] = 1;
                        queue.push_back(u);
                    }
            }
        }
        const auto is_eval_net = [&](int net) {
            const auto found = rail_of_.find(net);
            return found != rail_of_.end() && eval_rails[found->second] != 0;
        };
        std::vector<Region> sub_regions;
        std::optional<Box> sub_box;
        for (const Region& reg : plan.regions) {
            if (!is_eval_net(reg.net)) continue;
            sub_regions.push_back(reg);
            const std::size_t r = rail_of_.at(reg.net);
            if (region_bounds[r]) sub_box = sub_box ? layout::united(*sub_box, *region_bounds[r]) : region_bounds[r];
        }
        if (sub_regions.empty() || sub_regions.size() >= plan.regions.size() || !sub_box) return false;
        const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
        const Nm align = 2 * plane_step;
        const bool aligned = align > 0 && align % static_cast<Nm>(constants::island_cell.value) == 0 && align % static_cast<Nm>(constants::current_cell.value) == 0;
        Box sub_outline = board_.outline;
        if (aligned) {
            const Nm margin = 2 * rules_.least + 2 * rules_.clearance + 2 * align;
            const Nm kx0 = std::max<Nm>(0, (sub_box->x0 - margin - board_.outline.x0) / align);
            const Nm ky0 = std::max<Nm>(0, (sub_box->y0 - margin - board_.outline.y0) / align);
            const Nm kx1 = (std::max<Nm>(0, sub_box->x1 + margin - board_.outline.x0) + align - 1) / align;
            const Nm ky1 = (std::max<Nm>(0, sub_box->y1 + margin - board_.outline.y0) + align - 1) / align;
            sub_outline.x0 = std::min(board_.outline.x1, board_.outline.x0 + kx0 * align);
            sub_outline.y0 = std::min(board_.outline.y1, board_.outline.y0 + ky0 * align);
            sub_outline.x1 = std::min(board_.outline.x1, std::max(sub_outline.x0, board_.outline.x0 + kx1 * align));
            sub_outline.y1 = std::min(board_.outline.y1, std::max(sub_outline.y0, board_.outline.y0 + ky1 * align));
        }
        const Nm drill_pad = rules_.clearance + rules_.least;
        const Box drill_box{sub_outline.x0 - drill_pad, sub_outline.y0 - drill_pad, sub_outline.x1 + drill_pad, sub_outline.y1 + drill_pad};
        std::vector<const Item*> sub_drilled;
        sub_drilled.reserve(site_.drilled.size());
        for (const Item* item : site_.drilled)
            if (item->first <= layer_ && layer_ <= item->last && layout::overlaps(item->shape.bound(), drill_box)) sub_drilled.push_back(item);
        Board probe = board_;
        probe.outline = sub_outline;
        Layer& on = probe.rules.layers[layer_];
        on.kind = LayerKind::plane;
        on.regions = std::move(sub_regions);
        on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
        on.plane_net = on.regions.front().net;
        const PlaneGrid grid(on, probe.outline);
        const Islands islands(probe, layer_, sub_drilled);
        std::deque<Item> made;
        std::vector<PourLoad> loads;
        loads.reserve(loads_.size());
        std::vector<PourFinding> findings;
        std::vector<std::pair<std::size_t, std::vector<Spot>>> entries;
        std::vector<char> landed(loads_.size(), 0);
        std::vector<char> anchor_orphan(loads_.size(), 0);
        std::vector<double> magnitude(loads_.size(), 0);
        std::map<int, std::size_t> feed_loads, draw_loads;
        std::map<int, double> total_feed_amps, total_draw_amps;
        std::map<int, bool> direct_feed, direct_draw;
        const double anchor_floor = constants::feed_anchor_amps.value;
        const Nm anchor_reach = static_cast<Nm>(constants::feed_drop_reach.value);
        for (const PourLoad& load : loads_) {
            if (!is_eval_net(load.net)) continue;
            if (load.amps >= anchor_floor) {
                ++feed_loads[load.net];
                total_feed_amps[load.net] += load.amps;
            } else if (-load.amps >= anchor_floor) {
                ++draw_loads[load.net];
                total_draw_amps[load.net] += -load.amps;
            }
        }
        std::vector<char> called_drop = base_cache.called_drop;
        std::vector<std::optional<PinDrop>> phase_a_drops = base_cache.phase_a_drops;
        for (std::size_t idx = 0; idx < loads_.size(); ++idx)
            if (is_eval_net(loads_[idx].net)) {
                called_drop[idx] = 0;
                phase_a_drops[idx] = std::nullopt;
            }
        std::vector<PinDrop> chosen;
        std::vector<PinDrop> new_eval_drops;
        const auto planted_at = [&](PourLoad& load, const PinDrop& drop) {
            load.drills.clear();
            for (const Point at : drop.vias) {
                made.push_back(via(board_, load.net, at));
                load.drills.push_back(&made.back());
            }
        };
        for (std::size_t index = 0; index < loads_.size(); ++index) {
            if (!is_eval_net(loads_[index].net)) {
                if (base_cache.phase_a_drops[index]) chosen.push_back(*base_cache.phase_a_drops[index]);
                loads.push_back(loads_[index]);
                continue;
            }
            PourLoad load = loads_[index];
            magnitude[index] = std::abs(load.amps);
            const bool planted = std::any_of(load.drills.begin(), load.drills.end(), [&](const Item* item) {
                return item->first <= layer_ && layer_ <= item->last && on.net_at(centre_of(*item), &grid) == load.net;
            });
            landed[index] = planted;
            if (planted && load.amps >= anchor_floor) direct_feed[load.net] = true;
            if (planted && -load.amps >= anchor_floor) direct_draw[load.net] = true;
            if (!planted && !site_.dropped_pins.empty()) {
                std::set<std::string> seen_pins;
                std::vector<Point> reused_vias;
                bool reused_lands = false;
                const auto check_dropped = [&](const std::string& pin) {
                    if (!seen_pins.insert(pin).second) return;
                    const auto found = site_.dropped_pins.find(pin);
                    if (found == site_.dropped_pins.end()) return;
                    for (const Point at : found->second) {
                        reused_vias.push_back(at);
                        if (on.net_at(at, &grid) == load.net) reused_lands = true;
                    }
                };
                for (const std::string& pin : load.pins) check_dropped(pin);
                for (const Item* pad : load.pads) check_dropped(pad->owner);
                if (reused_lands) {
                    load.drills.clear();
                    for (const Point at : reused_vias) {
                        made.push_back(via(board_, load.net, at));
                        load.drills.push_back(&made.back());
                    }
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    loads.push_back(std::move(load));
                    continue;
                }
            }
            if (!planted) {
                const Nm margin = landing_margin(load.net);
                std::vector<Spot> legal;
                for (const Spot& spot : landings_[index])
                    if (on.holds(load.net, spot.first, margin, &grid)) legal.push_back(spot);
                const bool near = !legal.empty();
                const bool needs_wide = load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least;
                const bool heavy = needs_wide && vias_for(std::abs(load.amps), via_kind(load.net).drill) > 1;
                const bool sole_anchor = needs_wide && std::abs(load.amps) >= anchor_floor &&
                                         ((load.amps > 0 && feed_loads[load.net] == 1) || (load.amps < 0 && draw_loads[load.net] == 1));
                if (near && load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (near && -load.amps >= anchor_floor) direct_draw[load.net] = true;
                if (!near && heavy) {
                    called_drop[index] = 1;
                    if (std::optional<PinDrop> drop = cached_drop_for(index, load, owner, on, grid, islands, chosen, made)) {
                        phase_a_drops[index] = *drop;
                        new_eval_drops.push_back(*drop);
                        planted_at(load, *drop);
                        chosen.push_back(std::move(*drop));
                        landed[index] = 1;
                        if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                        if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                        loads.push_back(std::move(load));
                        continue;
                    }
                }
                if (!near && !heavy) {
                    const Nm cap = needs_wide && std::abs(load.amps) >= anchor_floor ? anchor_reach : Nm{0};
                    legal = far_spots(load, static_cast<int>(rail_of_.at(load.net)), owner, on, grid, cap);
                }
                if (!near && (heavy || (sole_anchor && legal.empty()))) {
                    anchor_orphan[index] = 1;
                    PourFinding finding;
                    finding.net = load.net;
                    finding.measured = false;
                    finding.amps = std::abs(load.amps);
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
                    std::string pins;
                    for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                    const Nm tried_reach = std::abs(load.amps) >= anchor_floor
                                               ? std::max({site_.reach, needs_of(load.net, finding.amps), anchor_reach})
                                               : std::max(site_.reach, needs_of(load.net, finding.amps));
                    finding.text = base.name + ": " + pins + " carry " + std::to_string(finding.amps) + " A, which needs " + std::to_string(vias_for(finding.amps, via_kind(load.net).drill)) +
                                   " vias into their pour, and none can land within " + std::to_string(layout::to_mm(tried_reach)) +
                                   " mm of them, so the router would take that current along a track to a place the plan cannot foresee";
                    findings.push_back(std::move(finding));
                }
                if (!legal.empty()) {
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    Nm nearest = legal.front().second;
                    for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
                    for (const Spot& spot : legal) {
                        if (near && spot.second > nearest + via_kind(load.net).pad) continue;
                        made.push_back(via(board_, load.net, spot.first));
                        load.drills.push_back(&made.back());
                    }
                    if (load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least) entries.emplace_back(index, std::move(legal));
                }
            }
            loads.push_back(std::move(load));
        }
        for (const auto& entry : feed_loads) {
            const int net = entry.first;
            const std::size_t count = entry.second;
            if (count == 0 || direct_feed[net]) continue;
            const double fed_amps = total_feed_amps[net];
            if (needs_of(net, fed_amps) <= rules_.least) continue;
            const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
            if (already) continue;
            PourFinding finding;
            finding.net = net;
            finding.measured = false;
            finding.amps = fed_amps;
            for (const PourLoad& load : loads_)
                if (load.net == net && load.amps >= anchor_floor)
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
            finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(fed_amps) +
                           " A of feed current with no feed pin over its pour or joined by a planned drop, so its copper was not measured";
            findings.push_back(std::move(finding));
        }
        for (const auto& entry : draw_loads) {
            const int net = entry.first;
            const std::size_t count = entry.second;
            if (count == 0 || direct_draw[net]) continue;
            const double drawn_amps = total_draw_amps[net];
            if (needs_of(net, drawn_amps) <= rules_.least) continue;
            const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
            if (already) continue;
            PourFinding finding;
            finding.net = net;
            finding.measured = false;
            finding.amps = drawn_amps;
            for (const PourLoad& load : loads_)
                if (load.net == net && -load.amps >= anchor_floor)
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
            finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(drawn_amps) +
                           " A of load current with no load pin over its pour or joined by a planned drop, so its copper was not measured";
            findings.push_back(std::move(finding));
        }
        for (std::size_t index = 0; index < loads.size(); ++index) {
            if (!is_eval_net(loads[index].net) || landed[index] || anchor_orphan[index] || loads[index].amps == 0) continue;
            std::optional<std::size_t> onto;
            Nm best = 0;
            for (std::size_t other = 0; other < loads.size(); ++other) {
                if (!landed[other] || loads[other].net != loads[index].net) continue;
                for (const Item* mine : loads[index].pads)
                    for (const Item* theirs : loads[other].pads) {
                        const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                        if (onto && away >= best) continue;
                        onto = other;
                        best = away;
                    }
            }
            if (!onto) continue;
            PourLoad& target = loads[*onto];
            target.amps += loads[index].amps;
            magnitude[*onto] += magnitude[index];
            target.pins.insert(target.pins.end(), loads[index].pins.begin(), loads[index].pins.end());
            if (std::abs(target.amps) <= magnitude[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
            loads[index].amps = 0;
        }
        for (auto& [index, envelope] : entries)
            if (loads[index].amps == 0 || needs_of(loads[index].net, std::abs(loads[index].amps)) <= rules_.least) envelope.clear();
        std::map<std::size_t, PourFinding> failing;
        for (const auto& [index, envelope] : entries) {
            if (envelope.empty()) continue;
            const PourLoad& load = loads[index];
            double opposite = 0;
            std::vector<const Item*> far;
            for (const PourLoad& other : loads) {
                if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
                opposite += std::abs(other.amps);
                for (const Item* item : other.drills)
                    if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
            }
            if (opposite == 0) continue;
            const double amps = std::min(std::abs(load.amps), opposite);
            const Nm needs = needs_of(load.net, amps);
            if (needs <= rules_.least) continue;
            const ViaKind& kind = via_kind(load.net);
            const std::size_t count = vias_for(std::abs(load.amps), kind.drill);
            const Nm pitch = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2;
            std::vector<Spot> ordered = envelope;
            std::stable_sort(ordered.begin(), ordered.end(), [](const Spot& a, const Spot& b) {
                return a.second != b.second ? a.second < b.second : a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x;
            });
            const Nm nearest = ordered.front().second;
            std::vector<Point> starts;
            const std::size_t start_limit = static_cast<std::size_t>(constants::judge_starts.value);
            for (const Spot& spot : ordered)
                if (starts.size() < start_limit && spot.second <= nearest + kind.pad &&
                    std::all_of(starts.begin(), starts.end(), [&](Point start) { return spacing(start, spot.first) >= 2 * kind.pad; }))
                    starts.push_back(spot.first);
            if (starts.empty() && !ordered.empty()) starts.push_back(ordered.front().first);
            std::optional<PourFinding> worst;
            for (const Point start : starts) {
                std::vector<Point> cluster{start};
                while (cluster.size() < count) {
                    std::optional<Point> next;
                    std::pair<Nm, Nm> best{0, 0};
                    for (const Spot& spot : ordered) {
                        if (spacing(start, spot.first) > static_cast<Nm>(count) * pitch || std::any_of(cluster.begin(), cluster.end(), [&](Point taken) { return spacing(taken, spot.first) < pitch; })) continue;
                        const std::pair<Nm, Nm> rank{(spot.second - nearest) / pitch, spacing(start, spot.first)};
                        if (next && rank >= best) continue;
                        next = spot.first;
                        best = rank;
                    }
                    if (!next) break;
                    cluster.push_back(*next);
                }
                std::vector<const Item*> from;
                Box hull{start.x, start.y, start.x, start.y};
                for (const Point at : cluster) {
                    made.push_back(via(board_, load.net, at));
                    from.push_back(&made.back());
                    hull = layout::united(hull, Box{at.x, at.y, at.x, at.y});
                }
                PourFinding finding;
                finding.net = load.net;
                finding.amps = amps;
                finding.needs = needs;
                const std::vector<std::size_t> under = islands.under(*from.front());
                if (under.empty()) finding.neck.push_back(start);
                else {
                    const Nm out = kind.pad / 2 + depth;
                    const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
                    std::vector<const Item*> to = far;
                    for (std::size_t side = 0; side < std::size(corners); ++side) {
                        made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                        to.push_back(&made.back());
                    }
                    const Nm margin = static_cast<Nm>(constants::current_cell.value);
                    const Box window{hull.x0 - out - margin, hull.y0 - out - margin, hull.x1 + out + margin, hull.y1 + out + margin};
                    finding.has = islands.width_between(under.front(), from, to, needs, &finding.neck, &window);
                }
                if (finding.has >= needs || (worst && needs - finding.has <= worst->needs - worst->has)) continue;
                std::string pins;
                for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                finding.text = base.name + ": " + std::to_string(amps) + " A from " + pins + " through " + std::to_string(cluster.size()) + " vias at " + std::to_string(layout::to_mm(start.x)) + "," +
                               std::to_string(layout::to_mm(start.y)) + ", where its vias can land, crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide within " +
                               std::to_string(layout::to_mm(depth)) + " mm of them where " + std::to_string(layout::to_mm(needs)) + " mm is needed";
                worst = std::move(finding);
            }
            if (worst) failing.emplace(index, std::move(*worst));
        }
        struct PhaseBTask {
            std::size_t load_index = 0;
            double abs_amps = 0.0;
            const PinDrop* cached = nullptr;
        };
        std::vector<PhaseBTask> tasks;
        for (const auto& entry : failing) tasks.push_back({entry.first, std::abs(loads[entry.first].amps), nullptr});
        for (const PhaseBDrop& entry : base_cache.phase_b_drops)
            if (!is_eval_net(loads_[entry.load_index].net)) tasks.push_back({entry.load_index, entry.abs_amps, &entry.drop});
        std::sort(tasks.begin(), tasks.end(), [](const PhaseBTask& a, const PhaseBTask& b) {
            return a.abs_amps != b.abs_amps ? a.abs_amps > b.abs_amps : a.load_index < b.load_index;
        });
        std::vector<PhaseBDrop> phase_b_drops;
        for (const PhaseBTask& task : tasks) {
            if (task.cached != nullptr) {
                phase_b_drops.push_back({task.load_index, task.abs_amps, *task.cached});
                chosen.push_back(*task.cached);
                continue;
            }
            called_drop[task.load_index] = 1;
            if (std::optional<PinDrop> drop = cached_drop_for(task.load_index, loads[task.load_index], owner, on, grid, islands, chosen, made);
                drop && drop->needs - drop->has < failing.at(task.load_index).needs - failing.at(task.load_index).has) {
                phase_b_drops.push_back({task.load_index, task.abs_amps, *drop});
                new_eval_drops.push_back(*drop);
                planted_at(loads[task.load_index], *drop);
                chosen.push_back(std::move(*drop));
                failing.erase(task.load_index);
            }
        }
        for (const PinDrop& d : new_eval_drops) {
            const Box dbox = drop_bound(d);
            for (std::size_t u = 0; u < rails_.size(); ++u)
                if (!eval_rails[u] && touches_rail(dbox, u)) return false;
        }
        for (auto& entry : failing) findings.push_back(std::move(entry.second));
        std::optional<Islands> carved;
        if (!chosen.empty()) {
            const std::size_t before = probe.fixed.size();
            for (Item& item : drop_items(board_, chosen)) probe.fixed.push_back(std::move(item));
            std::vector<const Item*> extra;
            for (std::size_t at = before; at < probe.fixed.size(); ++at)
                if (probe.fixed[at].kind == ItemKind::via && layout::overlaps(probe.fixed[at].shape.bound(), drill_box)) extra.push_back(&probe.fixed[at]);
            if (!extra.empty()) carved = islands.carved_with(probe, layer_, extra);
        }
        const Islands& active_islands = carved ? *carved : islands;
        std::vector<PourLoad> eval_loads;
        for (const PourLoad& load : loads)
            if (is_eval_net(load.net)) eval_loads.push_back(load);
        for (PourFinding& finding : judge_pours(probe, layer_, active_islands, eval_loads, shares_)) findings.push_back(std::move(finding));
        if (findings.empty() && variant_.relief) {
            bool all_untouched_ok = true;
            for (std::size_t u = 0; u < rails_.size(); ++u)
                if (!eval_rails[u] && base_cache.pre_guard_failed[u]) {
                    all_untouched_ok = false;
                    break;
                }
            if (all_untouched_ok) return false;
        }
        plan.drops = std::move(chosen);
        for (std::size_t u = 0; u < rails_.size(); ++u)
            if (!eval_rails[u]) {
                plan.rails[u] = base_plan.rails[u];
                necks[u] = base_necks[u];
            } else {
                necks[u].clear();
            }
        for (const auto& [net, rail_idx] : rail_of_) {
            if (!eval_rails[rail_idx]) continue;
            double fed_on = 0.0, drawn_on = 0.0;
            for (std::size_t idx = 0; idx < loads.size(); ++idx) {
                if (!landed[idx] || loads[idx].net != net || loads[idx].amps == 0) continue;
                if (loads[idx].amps > 0) fed_on += loads[idx].amps;
                else drawn_on += -loads[idx].amps;
            }
            const double flowed = std::min(fed_on, drawn_on);
            if (flowed > plan.rails[rail_idx].current) plan.rails[rail_idx].current = flowed;
        }
        for (const PourFinding& finding : findings) {
            const auto found = rail_of_.find(finding.net);
            if (found == rail_of_.end() || !eval_rails[found->second]) continue;
            RailReport& report = plan.rails[found->second];
            report.findings.push_back(finding.text);
            const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, needs_of(finding.net, finding.amps)), has = finding.measured ? finding.has : 0;
            if (needs - has <= report.needed - report.corridor) continue;
            report.needed = needs;
            report.corridor = has;
            std::vector<std::size_t>& neck = necks[found->second];
            neck.clear();
            Nm column_sum = 0, row_sum = 0;
            for (const Point at : finding.neck) {
                column_sum += at.x;
                row_sum += at.y;
                const std::int64_t column = (at.x - grid_.origin.x) / grid_.cell, row = (at.y - grid_.origin.y) / grid_.cell;
                if (grid_.inside(column, row)) neck.push_back(grid_.index(column, row));
            }
            if (!finding.neck.empty()) report.weakest = {column_sum / static_cast<Nm>(finding.neck.size()), row_sum / static_cast<Nm>(finding.neck.size())};
        }
        if (cache_out != nullptr) {
            cache_out->called_drop = std::move(called_drop);
            cache_out->phase_a_drops = std::move(phase_a_drops);
            cache_out->phase_b_drops = std::move(phase_b_drops);
            cache_out->pre_guard_failed = base_cache.pre_guard_failed;
            for (std::size_t r = 0; r < rails_.size(); ++r)
                if (eval_rails[r]) cache_out->pre_guard_failed[r] = !plan.rails[r].findings.empty();
            cache_out->guard_ran = false;
        }
        return true;
    }

    void judge(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks, JudgeCache* cache_out = nullptr) const {
        if (!carrying_) {
            if (cache_out != nullptr) {
                cache_out->called_drop.assign(loads_.size(), 0);
                cache_out->phase_a_drops.assign(loads_.size(), std::nullopt);
                cache_out->phase_b_drops.clear();
                cache_out->pre_guard_failed.assign(rails_.size(), 0);
                cache_out->guard_ran = false;
            }
            return;
        }
        const Layer& base = board_.rules.layers[layer_];
        if (base.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + base.name + ", so its pours cannot be sized");
        if (cache_out != nullptr) {
            cache_out->called_drop.assign(loads_.size(), 0);
            cache_out->phase_a_drops.assign(loads_.size(), std::nullopt);
            cache_out->phase_b_drops.clear();
            cache_out->pre_guard_failed.assign(rails_.size(), 0);
            cache_out->guard_ran = false;
        }
        Board probe = board_;
        Layer& on = probe.rules.layers[layer_];
        on.kind = LayerKind::plane;
        on.regions = plan.regions;
        on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
        on.plane_net = plan.regions.empty() ? no_net : plan.regions.front().net;
        const PlaneGrid grid(on, probe.outline);
        const Islands islands(probe, layer_, site_.drilled);
        std::deque<Item> made;
        std::vector<PourLoad> loads;
        std::vector<PourFinding> findings;
        std::vector<std::pair<std::size_t, std::vector<Spot>>> entries;
        std::vector<char> landed(loads_.size(), 0);
        std::vector<char> anchor_orphan(loads_.size(), 0);
        std::vector<double> magnitude(loads_.size(), 0);
        std::map<int, std::size_t> feed_loads, draw_loads;
        std::map<int, double> total_feed_amps, total_draw_amps;
        std::map<int, bool> direct_feed, direct_draw;
        const double anchor_floor = constants::feed_anchor_amps.value;
        const Nm anchor_reach = static_cast<Nm>(constants::feed_drop_reach.value);
        for (const PourLoad& load : loads_) {
            if (load.amps >= anchor_floor) {
                ++feed_loads[load.net];
                total_feed_amps[load.net] += load.amps;
            } else if (-load.amps >= anchor_floor) {
                ++draw_loads[load.net];
                total_draw_amps[load.net] += -load.amps;
            }
        }
        std::vector<PinDrop> chosen;
        const auto planted_at = [&](PourLoad& load, const PinDrop& drop) {
            load.drills.clear();
            for (const Point at : drop.vias) {
                made.push_back(via(board_, load.net, at));
                load.drills.push_back(&made.back());
            }
        };
        for (std::size_t index = 0; index < loads_.size(); ++index) {
            PourLoad load = loads_[index];
            magnitude[index] = std::abs(load.amps);
            const bool planted = std::any_of(load.drills.begin(), load.drills.end(), [&](const Item* item) {
                return item->first <= layer_ && layer_ <= item->last && on.net_at(centre_of(*item), &grid) == load.net;
            });
            landed[index] = planted;
            if (planted && load.amps >= anchor_floor) direct_feed[load.net] = true;
            if (planted && -load.amps >= anchor_floor) direct_draw[load.net] = true;
            if (!planted && !site_.dropped_pins.empty()) {
                std::set<std::string> seen_pins;
                std::vector<Point> reused_vias;
                bool reused_lands = false;
                const auto check_dropped = [&](const std::string& pin) {
                    if (!seen_pins.insert(pin).second) return;
                    const auto found = site_.dropped_pins.find(pin);
                    if (found == site_.dropped_pins.end()) return;
                    for (const Point at : found->second) {
                        reused_vias.push_back(at);
                        if (on.net_at(at, &grid) == load.net) reused_lands = true;
                    }
                };
                for (const std::string& pin : load.pins) check_dropped(pin);
                for (const Item* pad : load.pads) check_dropped(pad->owner);
                if (reused_lands) {
                    load.drills.clear();
                    for (const Point at : reused_vias) {
                        made.push_back(via(board_, load.net, at));
                        load.drills.push_back(&made.back());
                    }
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    loads.push_back(std::move(load));
                    continue;
                }
            }
            if (!planted) {
                const Nm margin = landing_margin(load.net);
                std::vector<Spot> legal;
                for (const Spot& spot : landings_[index])
                    if (on.holds(load.net, spot.first, margin, &grid)) legal.push_back(spot);
                const bool near = !legal.empty();
                const bool needs_wide = load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least;
                const bool heavy = needs_wide && vias_for(std::abs(load.amps), via_kind(load.net).drill) > 1;
                const bool sole_anchor = needs_wide && std::abs(load.amps) >= anchor_floor &&
                                         ((load.amps > 0 && feed_loads[load.net] == 1) || (load.amps < 0 && draw_loads[load.net] == 1));
                if (near && load.amps >= anchor_floor) direct_feed[load.net] = true;
                if (near && -load.amps >= anchor_floor) direct_draw[load.net] = true;
                if (!near && heavy) {
                    if (cache_out != nullptr) cache_out->called_drop[index] = 1;
                    if (std::optional<PinDrop> drop = cached_drop_for(index, load, owner, on, grid, islands, chosen, made)) {
                        if (cache_out != nullptr) cache_out->phase_a_drops[index] = *drop;
                        planted_at(load, *drop);
                        chosen.push_back(std::move(*drop));
                        landed[index] = 1;
                        if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                        if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                        loads.push_back(std::move(load));
                        continue;
                    }
                }
                if (!near && !heavy) {
                    const Nm cap = needs_wide && std::abs(load.amps) >= anchor_floor ? anchor_reach : Nm{0};
                    legal = far_spots(load, static_cast<int>(rail_of_.at(load.net)), owner, on, grid, cap);
                }
                if (!near && (heavy || (sole_anchor && legal.empty()))) {
                    anchor_orphan[index] = 1;
                    PourFinding finding;
                    finding.net = load.net;
                    finding.measured = false;
                    finding.amps = std::abs(load.amps);
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
                    std::string pins;
                    for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                    const Nm tried_reach = std::abs(load.amps) >= anchor_floor
                                               ? std::max({site_.reach, needs_of(load.net, finding.amps), anchor_reach})
                                               : std::max(site_.reach, needs_of(load.net, finding.amps));
                    finding.text = base.name + ": " + pins + " carry " + std::to_string(finding.amps) + " A, which needs " + std::to_string(vias_for(finding.amps, via_kind(load.net).drill)) +
                                   " vias into their pour, and none can land within " + std::to_string(layout::to_mm(tried_reach)) +
                                   " mm of them, so the router would take that current along a track to a place the plan cannot foresee";
                    findings.push_back(std::move(finding));
                }
                if (!legal.empty()) {
                    landed[index] = 1;
                    if (load.amps >= anchor_floor) direct_feed[load.net] = true;
                    if (-load.amps >= anchor_floor) direct_draw[load.net] = true;
                    Nm nearest = legal.front().second;
                    for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
                    for (const Spot& spot : legal) {
                        if (near && spot.second > nearest + via_kind(load.net).pad) continue;
                        made.push_back(via(board_, load.net, spot.first));
                        load.drills.push_back(&made.back());
                    }
                    if (load.amps != 0 && needs_of(load.net, std::abs(load.amps)) > rules_.least) entries.emplace_back(index, std::move(legal));
                }
            }
            loads.push_back(std::move(load));
        }
        for (const auto& entry : feed_loads) {
            const int net = entry.first;
            const std::size_t count = entry.second;
            if (count == 0 || direct_feed[net]) continue;
            const double fed_amps = total_feed_amps[net];
            if (needs_of(net, fed_amps) <= rules_.least) continue;
            const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
            if (already) continue;
            PourFinding finding;
            finding.net = net;
            finding.measured = false;
            finding.amps = fed_amps;
            for (const PourLoad& load : loads_)
                if (load.net == net && load.amps >= anchor_floor)
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
            finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(fed_amps) +
                           " A of feed current with no feed pin over its pour or joined by a planned drop, so its copper was not measured";
            findings.push_back(std::move(finding));
        }
        for (const auto& entry : draw_loads) {
            const int net = entry.first;
            const std::size_t count = entry.second;
            if (count == 0 || direct_draw[net]) continue;
            const double drawn_amps = total_draw_amps[net];
            if (needs_of(net, drawn_amps) <= rules_.least) continue;
            const bool already = std::any_of(findings.begin(), findings.end(), [&](const PourFinding& f) { return f.net == net && !f.measured; });
            if (already) continue;
            PourFinding finding;
            finding.net = net;
            finding.measured = false;
            finding.amps = drawn_amps;
            for (const PourLoad& load : loads_)
                if (load.net == net && -load.amps >= anchor_floor)
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
            finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(net)].name + " has " + std::to_string(drawn_amps) +
                           " A of load current with no load pin over its pour or joined by a planned drop, so its copper was not measured";
            findings.push_back(std::move(finding));
        }
        for (std::size_t index = 0; index < loads.size(); ++index) {
            if (landed[index] || anchor_orphan[index] || loads[index].amps == 0) continue;
            std::optional<std::size_t> onto;
            Nm best = 0;
            for (std::size_t other = 0; other < loads.size(); ++other) {
                if (!landed[other] || loads[other].net != loads[index].net) continue;
                for (const Item* mine : loads[index].pads)
                    for (const Item* theirs : loads[other].pads) {
                        const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                        if (onto && away >= best) continue;
                        onto = other;
                        best = away;
                    }
            }
            if (!onto) continue;
            PourLoad& target = loads[*onto];
            target.amps += loads[index].amps;
            magnitude[*onto] += magnitude[index];
            target.pins.insert(target.pins.end(), loads[index].pins.begin(), loads[index].pins.end());
            if (std::abs(target.amps) <= magnitude[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
            loads[index].amps = 0;
        }
        for (auto& [index, envelope] : entries)
            if (loads[index].amps == 0 || needs_of(loads[index].net, std::abs(loads[index].amps)) <= rules_.least) envelope.clear();
        std::map<std::size_t, PourFinding> failing;
        for (const auto& [index, envelope] : entries) {
            if (envelope.empty()) continue;
            const PourLoad& load = loads[index];
            double opposite = 0;
            std::vector<const Item*> far;
            for (const PourLoad& other : loads) {
                if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
                opposite += std::abs(other.amps);
                for (const Item* item : other.drills)
                    if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
            }
            if (opposite == 0) continue;
            const double amps = std::min(std::abs(load.amps), opposite);
            const Nm needs = needs_of(load.net, amps);
            if (needs <= rules_.least) continue;
            const ViaKind& kind = via_kind(load.net);
            const std::size_t count = vias_for(std::abs(load.amps), kind.drill);
            const Nm pitch = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2;
            std::vector<Spot> ordered = envelope;
            std::stable_sort(ordered.begin(), ordered.end(), [](const Spot& a, const Spot& b) {
                return a.second != b.second ? a.second < b.second : a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x;
            });
            const Nm nearest = ordered.front().second;
            std::vector<Point> starts;
            const std::size_t start_limit = static_cast<std::size_t>(constants::judge_starts.value);
            for (const Spot& spot : ordered)
                if (starts.size() < start_limit && spot.second <= nearest + kind.pad &&
                    std::all_of(starts.begin(), starts.end(), [&](Point start) { return spacing(start, spot.first) >= 2 * kind.pad; }))
                    starts.push_back(spot.first);
            if (starts.empty() && !ordered.empty()) starts.push_back(ordered.front().first);
            std::optional<PourFinding> worst;
            for (const Point start : starts) {
                std::vector<Point> cluster{start};
                while (cluster.size() < count) {
                    std::optional<Point> next;
                    std::pair<Nm, Nm> best{0, 0};
                    for (const Spot& spot : ordered) {
                        if (spacing(start, spot.first) > static_cast<Nm>(count) * pitch || std::any_of(cluster.begin(), cluster.end(), [&](Point taken) { return spacing(taken, spot.first) < pitch; })) continue;
                        const std::pair<Nm, Nm> rank{(spot.second - nearest) / pitch, spacing(start, spot.first)};
                        if (next && rank >= best) continue;
                        next = spot.first;
                        best = rank;
                    }
                    if (!next) break;
                    cluster.push_back(*next);
                }
                std::vector<const Item*> from;
                Box hull{start.x, start.y, start.x, start.y};
                for (const Point at : cluster) {
                    made.push_back(via(board_, load.net, at));
                    from.push_back(&made.back());
                    hull = layout::united(hull, Box{at.x, at.y, at.x, at.y});
                }
                PourFinding finding;
                finding.net = load.net;
                finding.amps = amps;
                finding.needs = needs;
                const std::vector<std::size_t> under = islands.under(*from.front());
                if (under.empty()) finding.neck.push_back(start);
                else {
                    const Nm out = kind.pad / 2 + depth;
                    const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
                    std::vector<const Item*> to = far;
                    for (std::size_t side = 0; side < std::size(corners); ++side) {
                        made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                        to.push_back(&made.back());
                    }
                    const Nm margin = static_cast<Nm>(constants::current_cell.value);
                    const Box window{hull.x0 - out - margin, hull.y0 - out - margin, hull.x1 + out + margin, hull.y1 + out + margin};
                    finding.has = islands.width_between(under.front(), from, to, needs, &finding.neck, &window);
                }
                if (finding.has >= needs || (worst && needs - finding.has <= worst->needs - worst->has)) continue;
                std::string pins;
                for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                finding.text = base.name + ": " + std::to_string(amps) + " A from " + pins + " through " + std::to_string(cluster.size()) + " vias at " + std::to_string(layout::to_mm(start.x)) + "," +
                               std::to_string(layout::to_mm(start.y)) + ", where its vias can land, crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide within " +
                               std::to_string(layout::to_mm(depth)) + " mm of them where " + std::to_string(layout::to_mm(needs)) + " mm is needed";
                worst = std::move(finding);
            }
            if (worst) failing.emplace(index, std::move(*worst));
        }
        std::vector<std::size_t> short_entries;
        for (const auto& entry : failing) short_entries.push_back(entry.first);
        std::stable_sort(short_entries.begin(), short_entries.end(), [&](std::size_t one, std::size_t other) { return std::abs(loads[one].amps) > std::abs(loads[other].amps); });
        for (const std::size_t index : short_entries) {
            if (cache_out != nullptr) cache_out->called_drop[index] = 1;
            if (std::optional<PinDrop> drop = cached_drop_for(index, loads[index], owner, on, grid, islands, chosen, made); drop && drop->needs - drop->has < failing.at(index).needs - failing.at(index).has) {
                if (cache_out != nullptr) cache_out->phase_b_drops.push_back({index, std::abs(loads[index].amps), *drop});
                planted_at(loads[index], *drop);
                chosen.push_back(std::move(*drop));
                failing.erase(index);
            }
        }
        for (auto& entry : failing) findings.push_back(std::move(entry.second));
        std::optional<Islands> carved;
        if (!chosen.empty()) {
            const std::size_t before = probe.fixed.size();
            for (Item& item : drop_items(board_, chosen)) probe.fixed.push_back(std::move(item));
            std::vector<const Item*> extra;
            for (std::size_t at = before; at < probe.fixed.size(); ++at)
                if (probe.fixed[at].kind == ItemKind::via) extra.push_back(&probe.fixed[at]);
            carved = islands.carved_with(probe, layer_, extra);
        }
        plan.drops = chosen;
        for (const auto& [net, rail_idx] : rail_of_) {
            double fed_on = 0.0, drawn_on = 0.0;
            for (std::size_t idx = 0; idx < loads.size(); ++idx) {
                if (!landed[idx] || loads[idx].net != net || loads[idx].amps == 0) continue;
                if (loads[idx].amps > 0) fed_on += loads[idx].amps;
                else drawn_on += -loads[idx].amps;
            }
            const double flowed = std::min(fed_on, drawn_on);
            if (flowed > plan.rails[rail_idx].current) plan.rails[rail_idx].current = flowed;
        }
        const Islands& active_islands = carved ? *carved : islands;
        for (PourFinding& finding : judge_pours(probe, layer_, active_islands, loads, shares_)) findings.push_back(std::move(finding));
        if (cache_out != nullptr) {
            for (const PourFinding& finding : findings) {
                const auto found = rail_of_.find(finding.net);
                if (found != rail_of_.end()) cache_out->pre_guard_failed[found->second] = 1;
            }
        }
        if (findings.empty() && variant_.relief) {
            if (cache_out != nullptr) cache_out->guard_ran = true;
            const World weighed_world(probe);
            const PourGuard weighed(weighed_world, {layer_}, false, {{layer_, &active_islands}}, shares_);
            for (const PourShortfall& gap : weighed.shortfalls(0)) {
                PourFinding finding;
                finding.net = gap.net;
                finding.needs = gap.needs;
                finding.has = gap.has;
                finding.neck = gap.neck;
                finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(gap.net)].name + " brings each pin its share of the current through copper " +
                               std::to_string(layout::to_mm(gap.has)) + " mm wide where " + std::to_string(layout::to_mm(gap.needs)) +
                               " mm is needed, as the router's guard of the pour measures it";
                findings.push_back(std::move(finding));
            }
        }
        for (const PourFinding& finding : findings) {
            const auto found = rail_of_.find(finding.net);
            if (found == rail_of_.end()) continue;
            RailReport& report = plan.rails[found->second];
            report.findings.push_back(finding.text);
            const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, needs_of(finding.net, finding.amps)), has = finding.measured ? finding.has : 0;
            if (needs - has <= report.needed - report.corridor) continue;
            report.needed = needs;
            report.corridor = has;
            std::vector<std::size_t>& neck = necks[found->second];
            neck.clear();
            Nm column_sum = 0, row_sum = 0;
            for (const Point at : finding.neck) {
                column_sum += at.x;
                row_sum += at.y;
                const std::int64_t column = (at.x - grid_.origin.x) / grid_.cell, row = (at.y - grid_.origin.y) / grid_.cell;
                if (grid_.inside(column, row)) neck.push_back(grid_.index(column, row));
            }
            if (!finding.neck.empty()) report.weakest = {column_sum / static_cast<Nm>(finding.neck.size()), row_sum / static_cast<Nm>(finding.neck.size())};
        }
    }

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

PowerVariant power_variant(std::uint64_t seed) {
    PowerVariant variant;
    variant.seed = seed;
    if (seed == 0) return variant;
    variant.press = constants::power_press.value * std::pow(constants::press_spread.value, 2 * seed_fraction(seed, constants::axis_press.value, 0) - 1);
    variant.pinch = constants::power_pinch.value * std::pow(constants::pinch_spread.value, 2 * seed_fraction(seed, constants::axis_pinch.value, 0) - 1);
    variant.settle_laid = true;
    return variant;
}

PowerSeedChoice choose_power_seed(std::size_t seeds, const std::function<PowerSeedTrial(std::uint64_t)>& plan) {
    if (seeds == 0) throw RouteError("route: at least one power seed must be planned");
    PowerSeedChoice choice;
    for (std::uint64_t seed = 0; seed < seeds; ++seed) {
        choice.tried.push_back(plan(seed));
        const PowerSeedTrial& trial = choice.tried.back();
        if (trial.seed != seed) throw RouteError("route: the plan of power seed " + std::to_string(seed) + " came back as power seed " + std::to_string(trial.seed));
        if (trial.ample != (trial.missing == 0)) throw RouteError("route: power seed " + std::to_string(seed) + " is judged wide enough while copper is missing, or the other way round");
        if (trial.ample && trial.held) {
            choice.kept = choice.tried.size() - 1;
            break;
        }
        if (trial.last) {
            choice.kept = choice.tried.size() - 1;
            break;
        }
        const PowerSeedTrial& best = choice.tried[choice.kept];
        if (trial.missing < best.missing || (trial.missing == best.missing && trial.held && !best.held)) choice.kept = choice.tried.size() - 1;
    }
    return choice;
}

PowerSite power_site(const World& world, const std::vector<int>& nets, Nm cell, const PlanRules& rules, const std::vector<std::size_t>& layers) {
    if (cell <= 0) throw RouteError("route: a power site needs a positive cell size");
    const Board& board = world.board();
    PowerSite site;
    site.reach = static_cast<Nm>(constants::power_seek.value) * cell;
    std::vector<const Item*> joined;
    for (const Item& item : board.fixed) {
        if (item.kind == ItemKind::keepout) continue;
        if (item.drill > 0 || item.first != item.last) site.drilled.push_back(&item);
        if (item.net == no_net || std::find(nets.begin(), nets.end(), item.net) == nets.end()) continue;
        joined.push_back(&item);
        if (item.kind == ItemKind::pad && item.first == item.last) site.surface_pads[item.net].push_back(item.shape.bound());
    }
    for (PourLoad& load : pour_loads(board, joined))
        if (!load.pads.empty()) site.loads.push_back(std::move(load));
    const Nm step = static_cast<Nm>(constants::current_cell.value);
    const auto snap = [&](Nm value) { return (value >= 0 ? value / step : (value - step + 1) / step) * step; };
    for (const PourLoad& load : site.loads) {
        std::map<std::pair<Nm, Nm>, Nm> nearest;
        for (const Item* pad : load.pads) {
            const Box bound = pad->shape.bound();
            for (Nm y = snap(bound.y0 - site.reach); y <= bound.y1 + site.reach; y += step)
                for (Nm x = snap(bound.x0 - site.reach); x <= bound.x1 + site.reach; x += step) {
                    const Nm distance = apart_from({x, y}, bound);
                    if (distance > site.reach) continue;
                    const auto placed = nearest.emplace(std::make_pair(x, y), distance);
                    if (!placed.second) placed.first->second = std::min(placed.first->second, distance);
                }
        }
        std::vector<Spot> spots;
        for (const auto& [key, distance] : nearest)
            if (lands(world, site.surface_pads, rules, load.net, {key.first, key.second}, false)) spots.emplace_back(Point{key.first, key.second}, distance);
        site.landings.push_back(std::move(spots));
    }
    if (rules.clearance >= 0) {
        for (const std::size_t layer : layers)
            if (layer < board.rules.layers.size() && site.surveys.count(layer) == 0)
                site.surveys.emplace(layer, std::make_shared<const LayerSurvey>(build_layer_survey(world, layer, cell, rules.clearance)));
    }
    return site;
}

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules,
                     const std::map<int, double>& shares) {
    if (cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    return plan_power(world, power_site(world, rails, cell, rules), layer, rails, cell, variant, rules, shares);
}

PowerPlan plan_power(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules,
                     const std::map<int, double>& shares) {
    if (layer >= world.board().rules.layers.size() || cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    if (!(variant.press > 1) || !(variant.pinch >= 1)) throw RouteError("route: a power seed must grow the sharing charge each round and make a tight cell no cheaper than a roomy one");
    std::vector<int> laid = rails;
    seed_shuffle(laid, variant.seed, constants::axis_lay.value, layer);
    PowerPlan plan = Planner(world, site, layer, laid, cell, variant, rules, shares).run();
    const auto rank = [&](int net) { return std::find(rails.begin(), rails.end(), net) - rails.begin(); };
    std::stable_sort(plan.rails.begin(), plan.rails.end(), [&](const RailReport& one, const RailReport& two) { return rank(one.net) < rank(two.net); });
    return plan;
}

SplitStitch stitch_split_rails(const Board& board, const std::vector<PowerPlan>& plans, const std::map<int, std::vector<std::size_t>>& split_layers,
                               const std::map<std::pair<int, std::size_t>, double>& rail_shares, const PlanRules& rules) {
    SplitStitch out;
    if (split_layers.empty()) return out;
    Board probe = board;
    probe.rules.pad_vias = rules.pad_vias;
    std::vector<std::size_t> planned_layers;
    std::set<std::string> dropped_pin_names;
    for (const PowerPlan& plan : plans) {
        if (plan.layer >= probe.rules.layers.size()) continue;
        Layer& on = probe.rules.layers[plan.layer];
        on.kind = LayerKind::plane;
        on.regions = plan.regions;
        on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
        on.plane_net = plan.regions.empty() ? no_net : plan.regions.front().net;
        planned_layers.push_back(plan.layer);
        for (const PinDrop& drop : plan.drops) dropped_pin_names.insert(drop.pin);
        for (Item& item : drop_items(board, plan.drops)) probe.fixed.push_back(std::move(item));
    }
    std::sort(planned_layers.begin(), planned_layers.end());
    planned_layers.erase(std::unique(planned_layers.begin(), planned_layers.end()), planned_layers.end());
    if (planned_layers.empty()) return out;
    std::vector<const Item*> base_drilled;
    std::map<int, std::vector<Point>> used_drills;
    for (const Item& item : probe.fixed) {
        if (item.kind == ItemKind::keepout) continue;
        if (item.drill > 0 || item.first != item.last) {
            base_drilled.push_back(&item);
            if (item.net != no_net) used_drills[item.net].push_back(centre_of(item));
        }
    }
    std::map<std::size_t, PlaneGrid> grids;
    std::map<std::size_t, Islands> islands;
    std::map<std::size_t, const Islands*> prebuilt_islands;
    for (const std::size_t layer : planned_layers) {
        grids.emplace(layer, PlaneGrid(probe.rules.layers[layer], probe.outline));
        const auto [it, fresh] = islands.emplace(layer, Islands(probe, layer, base_drilled));
        prebuilt_islands.emplace(layer, &it->second);
    }
    const auto via_kind_of = [&](int net) -> const ViaKind& {
        return probe.rules.vias[probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class].via];
    };
    const auto landing_margin_of = [&](int net) -> Nm {
        return via_kind_of(net).pad / 2 + probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class].clearance;
    };
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    const Box limit = plan_limit(probe);
    const Grid lattice{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
    const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
    {
        World probe_world(probe);
        PourGuard foreign_guard(probe_world, planned_layers, false, prebuilt_islands);
        std::vector<const Item*> base_joined;
        for (const Item& item : probe.fixed)
            if (item.kind != ItemKind::keepout && item.net != no_net && (item.kind == ItemKind::pad || !item.sense)) base_joined.push_back(&item);
        const std::vector<PourLoad> base_loads = pour_loads(probe, base_joined);
        std::map<std::string, std::vector<Point>> added_drop_vias;
        std::set<std::string> tap_targets;
        for (const auto& [sense_owner, target_owner] : board.taps) tap_targets.insert(target_owner);
        std::vector<const Item*> sense_target_pads;
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::pad && tap_targets.count(item.owner) != 0) sense_target_pads.push_back(&item);
        std::map<std::string, std::vector<std::size_t>> dense_smd_parts, dense_all_parts;
        for (std::size_t id = 0; id < board.fixed.size(); ++id) {
            const Item& item = board.fixed[id];
            if (item.kind != ItemKind::pad) continue;
            const std::string part = item.owner.substr(0, item.owner.find('.'));
            dense_all_parts[part].push_back(id);
            if (item.first == item.last) dense_smd_parts[part].push_back(id);
        }
        std::vector<Box> crowded_guard_boxes;
        for (const auto& [name, ids] : dense_smd_parts) {
            if (ids.size() < static_cast<std::size_t>(constants::dense_pins.value)) continue;
            double middle_x = 0.0, middle_y = 0.0;
            const std::vector<std::size_t>& all = dense_all_parts.at(name);
            for (const std::size_t id : all) {
                middle_x += static_cast<double>(centre_of(board.fixed[id]).x);
                middle_y += static_cast<double>(centre_of(board.fixed[id]).y);
            }
            middle_x /= static_cast<double>(all.size());
            middle_y /= static_cast<double>(all.size());
            for (const std::size_t id : ids) {
                const Item& pad = board.fixed[id];
                if (pad.net == no_net) continue;
                const Box bound = pad.shape.bound();
                const Nm wide = bound.x1 - bound.x0, tall = bound.y1 - bound.y0;
                if (wide == tall) continue;
                const NetClass& pad_class = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
                bool crowded = false;
                for (const std::size_t other : ids)
                    if (other != id && !apart(pad.shape, board.fixed[other].shape, pad_class.track + 2 * pad_class.clearance)) {
                        crowded = true;
                        break;
                    }
                if (!crowded) continue;
                const Point centre = centre_of(pad);
                const bool long_x = wide > tall;
                const Nm sign = (long_x ? static_cast<double>(centre.x) >= middle_x : static_cast<double>(centre.y) >= middle_y) ? Nm{1} : Nm{-1};
                const Nm length = long_x ? wide : tall;
                const Nm reach = length / 2 + board.rules.vias[pad_class.via].pad + pad_class.clearance;
                const Point exit_end = long_x ? Point{centre.x + sign * reach, centre.y} : Point{centre.x, centre.y + sign * reach};
                const Nm pad_expand = pad_class.track / 2 + pad_class.clearance;
                crowded_guard_boxes.push_back(layout::grown(layout::spanning(centre, exit_end), pad_expand));
            }
        }
        for (const auto& split_entry : split_layers) {
            const int net = split_entry.first;
            const std::vector<std::size_t>& layers_of_net = split_entry.second;
            if (layers_of_net.size() < 2) continue;
            std::size_t primary = layers_of_net.front();
            double primary_share = 0.0;
            bool has_primary = false;
            for (const std::size_t layer : layers_of_net) {
                const auto found = rail_shares.find({net, layer});
                const double share = found != rail_shares.end() ? found->second : 1.0 / static_cast<double>(layers_of_net.size());
                if (!has_primary || share > primary_share) {
                    primary_share = share;
                    primary = layer;
                    has_primary = true;
                }
            }
            if (grids.count(primary) == 0 || islands.count(primary) == 0) continue;
            const ViaKind& kind = via_kind_of(net);
            const Nm closest = kind.drill + probe.rules.hole_spacing;
            const Nm margin = landing_margin_of(net);
            const NetClass& entry = probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class];
            const Nm sense_gap = entry.clearance + (probe.rules.least_track + 1) / 2;
            const bool primary_inner = primary > 0 && primary + 1 < probe.rules.layers.size();
            const Layer& on_primary = probe.rules.layers[primary];
            const PlaneGrid& primary_grid = grids.at(primary);
            const Islands& primary_islands = islands.at(primary);
            std::size_t positive_feed_load_count = 0;
            for (const PourLoad& load : base_loads)
                if (load.net == net && load.amps > 0.0) ++positive_feed_load_count;
            std::vector<const PourLoad*> heavy_smd;
            for (const PourLoad& load : base_loads) {
                if (load.net != net || load.amps == 0 || load.pads.empty()) continue;
                if (vias_for(std::abs(load.amps), kind.drill) <= 1) continue;
                const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
                if (has_tht) continue;
                const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                                      std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
                if (has_drop || !load.drills.empty()) continue;
                heavy_smd.push_back(&load);
            }
            std::stable_sort(heavy_smd.begin(), heavy_smd.end(), [](const PourLoad* a, const PourLoad* b) { return std::abs(a->amps) > std::abs(b->amps); });
            for (const PourLoad* load : heavy_smd) {
                const auto pad_it = std::find_if(load->pads.begin(), load->pads.end(), [&](const Item* item) {
                    return item->first == item->last && (item->first == 0 || item->first + 1 == probe.rules.layers.size());
                });
                if (pad_it == load->pads.end()) continue;
                const Item& smd_pad = **pad_it;
                const std::size_t face = smd_pad.first;
                const Layer& skin = probe.rules.layers[face];
                if (skin.copper <= 0) continue;
                const double amps = std::abs(load->amps);
                const Nm width = std::max(width_for(amps, skin.copper, false), entry.track);
                const std::size_t count = vias_for(amps, kind.drill);
                const Nm full_needs = on_primary.copper > 0 ? width_for(amps, on_primary.copper, primary_inner) : 0;
                const Nm base_reach = std::max(full_needs, static_cast<Nm>(constants::power_seek.value) * cell);
                const bool primary_feed = amps >= constants::feed_anchor_amps.value || (load->amps > 0.0 && positive_feed_load_count == 1);
                const Nm reach = primary_feed
                                     ? std::max(base_reach, static_cast<Nm>(constants::feed_drop_reach.value))
                                     : base_reach;
                const Box box = smd_pad.shape.bound();
                const Point from = centre_of(smd_pad);
                const bool tapped = std::any_of(probe.taps.begin(), probe.taps.end(), [&](const auto& tap) { return tap.second == smd_pad.owner; });
                const Nm half_w = (box.x1 - box.x0) / 2, half_h = (box.y1 - box.y0) / 2;
                const Nm max_ray = reach + std::max(box.x1 - box.x0, box.y1 - box.y0);
                const Nm target_needs = static_cast<Nm>(std::ceil(static_cast<double>(full_needs) * std::max(0.0, primary_share)));
                std::vector<const Item*> far;
                for (const PourLoad& other : base_loads) {
                    if (other.net != net || other.amps == 0 || (other.amps > 0) == (load->amps > 0)) continue;
                    for (const Item* item : other.drills)
                        if (item->first <= primary && primary <= item->last) far.push_back(item);
                }
                const Nm fine_split = static_cast<Nm>(constants::island_cell.value);
                const Nm loss_split = 2 * (rules.least / 2 / fine_split) * fine_split + 2 * static_cast<Nm>(constants::current_cell.value);
                const Nm depth_split = (target_needs + loss_split + 1) / 2;
                std::deque<Item> split_measure_made;
                const auto measure_vias_split = [&](const std::vector<Point>& vias, Point anchor_via) -> Nm {
                    if (target_needs <= 0) return 0;
                    std::vector<const Item*> sources;
                    Box hull{anchor_via.x, anchor_via.y, anchor_via.x, anchor_via.y};
                    for (const Point spot : vias) {
                        split_measure_made.push_back(via(probe, net, spot));
                        sources.push_back(&split_measure_made.back());
                        hull = layout::united(hull, Box{spot.x, spot.y, spot.x, spot.y});
                    }
                    const std::vector<std::size_t> under = primary_islands.under(via(probe, net, anchor_via));
                    if (under.empty()) return -1;
                    const Nm out_pad = kind.pad / 2 + depth_split;
                    const Nm edge = static_cast<Nm>(constants::current_cell.value);
                    const Box window{hull.x0 - out_pad - edge, hull.y0 - out_pad - edge, hull.x1 + out_pad + edge, hull.y1 + out_pad + edge};
                    const Point corners[] = {{hull.x0 - out_pad, hull.y0 - out_pad}, {hull.x1 + out_pad, hull.y0 - out_pad}, {hull.x1 + out_pad, hull.y1 + out_pad}, {hull.x0 - out_pad, hull.y1 + out_pad}};
                    std::vector<const Item*> sinks = far;
                    for (std::size_t side = 0; side < std::size(corners); ++side) {
                        split_measure_made.push_back(Item{ItemKind::track, net, primary, primary, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                        sinks.push_back(&split_measure_made.back());
                    }
                    return primary_islands.width_between(under.front(), sources, sinks, target_needs, nullptr, &window);
                };
                const auto try_drop = [&](Point start, Point anchor, Nm step_x, Nm step_y, const std::vector<Point>& prefix, std::size_t& overlap_hits, Nm vip_inset) -> std::optional<PinDrop> {
                    std::vector<Point> vias;
                    vias.reserve(count);
                    overlap_hits = 0;
                    for (std::size_t step = 0; step < count; ++step) {
                        const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        if (!within(v.shape, probe.outline, probe.rules.edge_clearance) || !probe_world.clear_of(v) || !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset)) return std::nullopt;
                        if (!on_primary.holds(net, spot, margin, &primary_grid) || primary_islands.under(v).empty() || !foreign_guard.admits(v)) return std::nullopt;
                        const auto& existing = used_drills[net];
                        if (std::any_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return std::nullopt;
                        for (const std::size_t other_layer : layers_of_net)
                            if (other_layer != primary && grids.count(other_layer) != 0 && islands.count(other_layer) != 0 &&
                                probe.rules.layers[other_layer].holds(net, spot, margin, &grids.at(other_layer)) && !islands.at(other_layer).under(v).empty())
                                ++overlap_hits;
                        vias.push_back(spot);
                    }
                    std::vector<Point> raw = prefix;
                    raw.push_back(vias.back());
                    const std::vector<Point> simplified = simplify_path(raw);
                    std::vector<Point> path;
                    std::vector<Nm> widths;
                    std::vector<Item> feeders;
                    if (!build_feeder_segments(probe, probe_world, net, face, box, width, entry.track, cell, simplified, planned_drop,
                                               [](const Item&) { return true; }, path, widths, feeders))
                        return std::nullopt;
                    if (tapped) {
                        const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                        const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                            return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                        });
                        if (!sense_open) return std::nullopt;
                    }
                    const Nm has = measure_vias_split(vias, vias.front());
                    if (has < 0) return std::nullopt;
                    return PinDrop{net, smd_pad.owner, face, anchor, width, target_needs, has, std::move(vias), std::move(path), std::move(widths)};
                };
                const Nm widest_split = count > 1 ? std::max(closest, target_needs / static_cast<Nm>(count - 1)) : closest;
                const std::size_t steps_split = widest_split > closest ? static_cast<std::size_t>((widest_split - closest) / cell) : 0;
                const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
                std::optional<PinDrop> best_drop;
                std::optional<PinDrop> partial_same;
                const std::size_t max_hits = count * (layers_of_net.size() - 1);
                const std::size_t trial_limit = static_cast<std::size_t>(constants::drop_trials.value);
                const auto record_partial = [&](const std::optional<PinDrop>& cand) {
                    if (cand && (!partial_same || cand->has > partial_same->has)) partial_same = cand;
                };
                const auto try_spread_split = [&](const auto& make_at, std::size_t& out_hits) -> std::optional<PinDrop> {
                    std::size_t h0 = 0;
                    const std::optional<PinDrop> compact = make_at(closest, h0);
                    if (compact) {
                        if (compact->has >= target_needs) {
                            out_hits = h0;
                            return compact;
                        }
                        record_partial(compact);
                    }
                    for (std::size_t spread = steps_split + 1; spread-- > 1;) {
                        std::size_t h = 0;
                        const std::optional<PinDrop> wide = make_at(closest + static_cast<Nm>(spread) * cell, h);
                        if (!wide) continue;
                        record_partial(wide);
                        if (wide->has < target_needs) break;
                        std::size_t low = 1, high = spread;
                        std::optional<PinDrop> kept = wide;
                        std::size_t kept_h = h;
                        while (low < high) {
                            const std::size_t mid = low + (high - low) / 2;
                            std::size_t mh = 0;
                            const std::optional<PinDrop> closer = make_at(closest + static_cast<Nm>(mid) * cell, mh);
                            if (closer && closer->has >= target_needs) {
                                kept = closer;
                                kept_h = mh;
                                high = mid;
                            } else {
                                low = mid + 1;
                            }
                        }
                        out_hits = kept_h;
                        return kept;
                    }
                    return std::nullopt;
                };
                for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                    if (best_drop) break;
                    std::size_t best_hits = 0;
                    Nm best_away = std::numeric_limits<Nm>::max();
                    for (const bool diagonal : {false, true}) {
                        if (best_drop && best_hits >= max_hits) break;
                        const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
                        struct RaySpot {
                            Nm away = 0;
                            Point start;
                            Point anchor;
                            int ux = 0, uy = 0;
                        };
                        std::vector<RaySpot> ray_spots;
                        for (const auto& [ux, uy] : dirs) {
                            Point anchor = from;
                            if (tapped) {
                                if (!diagonal) {
                                    anchor = {std::clamp(from.x + static_cast<Nm>(ux) * half_w, box.x0, box.x1), std::clamp(from.y + static_cast<Nm>(uy) * half_h, box.y0, box.y1)};
                                } else {
                                    const Nm shift = std::min(half_w, half_h);
                                    anchor = {from.x + static_cast<Nm>(ux) * shift, from.y + static_cast<Nm>(uy) * shift};
                                }
                            }
                            for (Nm dist = cell; dist <= max_ray; dist += cell) {
                                const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                                const Point start{from.x + static_cast<Nm>(ux) * delta, from.y + static_cast<Nm>(uy) * delta};
                                const Nm away = apart_from(start, box);
                                if (away > reach) break;
                                if (static_cast<__int128>(start.x - anchor.x) * ux + static_cast<__int128>(start.y - anchor.y) * uy < 0) continue;
                                if (!on_primary.holds(net, start, margin, &primary_grid)) continue;
                                ray_spots.push_back({away, start, anchor, ux, uy});
                            }
                        }
                        std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& a, const RaySpot& b) { return a.away < b.away; });
                        std::vector<Point> tried_starts;
                        for (const RaySpot& spot : ray_spots) {
                            if (tried_starts.size() >= trial_limit) break;
                            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                            std::size_t hits = 0;
                            if (std::optional<PinDrop> candidate = try_spread_split(
                                    [&](Nm pitch, std::size_t& out_h) {
                                        const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                                        return try_drop(spot.start, spot.anchor, step_x, step_y, {spot.anchor, spot.start}, out_h, vip_inset);
                                    },
                                    hits)) {
                                tried_starts.push_back(spot.start);
                                if (!best_drop || hits > best_hits || (hits == best_hits && spot.away < best_away)) {
                                    best_drop = std::move(candidate);
                                    best_hits = hits;
                                    best_away = spot.away;
                                    if (best_hits >= max_hits) break;
                                }
                            }
                        }
                    }
                    if (!best_drop && lattice.columns > 0 && lattice.rows > 0) {
                        const std::int64_t c0 = std::max<std::int64_t>(0, (box.x0 - reach - lattice.origin.x) / lattice.cell);
                        const std::int64_t c1 = std::min(lattice.columns - 1, (box.x1 + reach - lattice.origin.x) / lattice.cell);
                        const std::int64_t r0 = std::max<std::int64_t>(0, (box.y0 - reach - lattice.origin.y) / lattice.cell);
                        const std::int64_t r1 = std::min(lattice.rows - 1, (box.y1 + reach - lattice.origin.y) / lattice.cell);
                        std::vector<std::pair<Nm, Point>> cells;
                        for (std::int64_t r = r0; r <= r1; ++r)
                            for (std::int64_t c = c0; c <= c1; ++c) {
                                const Point pt = lattice.centre(c, r);
                                const Nm away = apart_from(pt, box);
                                if (away > reach || !on_primary.holds(net, pt, margin, &primary_grid)) continue;
                                cells.emplace_back(away, pt);
                            }
                        std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                        std::vector<Point> tried_starts;
                        for (const auto& cell_entry : cells) {
                            const Nm away = cell_entry.first;
                            const Point start = cell_entry.second;
                            if (tried_starts.size() >= trial_limit) break;
                            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                            const Nm dx = start.x - from.x, dy = start.y - from.y;
                            if (dx == 0 && dy == 0) continue;
                            Point anchor = from;
                            if (tapped) {
                                if (std::abs(dx) > std::abs(dy)) anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                                else if (std::abs(dy) > std::abs(dx)) anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                                else {
                                    const Nm shift = std::min(half_w, half_h);
                                    anchor = {from.x + (dx > 0 ? shift : -shift), from.y + (dy > 0 ? shift : -shift)};
                                }
                            }
                            const Nm ex = start.x - anchor.x, ey = start.y - anchor.y;
                            const Nm ax = std::abs(ex), ay = std::abs(ey);
                            std::vector<std::vector<Point>> prefixes;
                            if (ax == 0 || ay == 0 || ax == ay) {
                                prefixes.push_back({anchor, start});
                            } else {
                                const Nm diag = std::min(ax, ay);
                                const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                                prefixes.push_back({anchor, {anchor.x + sx * diag, anchor.y + sy * diag}, start});
                                const Point elbow = ax > ay ? Point{anchor.x + sx * (ax - diag), anchor.y} : Point{anchor.x, anchor.y + sy * (ay - diag)};
                                prefixes.push_back({anchor, elbow, start});
                            }
                            bool found_here = false;
                            for (const bool diagonal : {false, true}) {
                                const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
                                for (const auto& dir : dirs) {
                                    for (const std::vector<Point>& prefix : prefixes) {
                                        std::size_t hits = 0;
                                        if (std::optional<PinDrop> candidate = try_spread_split(
                                                [&](Nm pitch, std::size_t& out_h) {
                                                    const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                                    return try_drop(start, anchor, step_x, step_y, prefix, out_h, vip_inset);
                                                },
                                                hits)) {
                                            found_here = true;
                                            if (!best_drop || hits > best_hits || (hits == best_hits && away < best_away)) {
                                                best_drop = std::move(candidate);
                                                best_hits = hits;
                                                best_away = away;
                                            }
                                            break;
                                        }
                                    }
                                    if (best_drop && best_hits >= max_hits) break;
                                }
                                if (best_drop && best_hits >= max_hits) break;
                            }
                            if (found_here) tried_starts.push_back(start);
                            if (best_drop && best_hits >= max_hits) break;
                        }
                    }
                }
                if (!best_drop && count > 1 && probe.rules.layers.size() >= 2) {
                    const std::vector<Item> no_near;
                    const auto opp_spot_ok = [&](Point spot, Nm vip_inset) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        if (!within(v.shape, probe.outline, probe.rules.edge_clearance) || !probe_world.clear_of(v) ||
                            !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset) || !foreign_guard.admits(v))
                            return false;
                        const auto& existing = used_drills[net];
                        return std::none_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; });
                    };
                    const auto opp_gang_pour_ok = [&](Point spot) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        for (const std::size_t layer : layers_of_net)
                            if (grids.count(layer) != 0 && islands.count(layer) != 0 &&
                                probe.rules.layers[layer].holds(net, spot, margin, &grids.at(layer)) && !islands.at(layer).under(v).empty())
                                return true;
                        return false;
                    };
                    const auto opp_spread_pour_ok = [&](Point spot) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        return on_primary.holds(net, spot, margin, &primary_grid) && !primary_islands.under(v).empty();
                    };
                    const auto opp_overlap_hits = [&](const std::vector<Point>& vias) -> std::size_t {
                        std::size_t hits = 0;
                        for (const Point spot : vias) {
                            Item v = via(probe, net, spot);
                            v.owner = planned_drop;
                            for (const std::size_t other_layer : layers_of_net)
                                if (other_layer != primary && grids.count(other_layer) != 0 && islands.count(other_layer) != 0 &&
                                    probe.rules.layers[other_layer].holds(net, spot, margin, &grids.at(other_layer)) && !islands.at(other_layer).under(v).empty())
                                    ++hits;
                        }
                        return hits;
                    };
                    for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                        const OppFaceHandoffInput opp_in{probe, probe_world, net, smd_pad, amps, target_needs, reach, cell, vip_inset, tapped, no_near, used_drills[net], opp_spot_ok, opp_gang_pour_ok, opp_spread_pour_ok, measure_vias_split, opp_overlap_hits, {}};
                        if (std::optional<PinDrop> opp = find_opposite_face_drop(opp_in)) {
                            if (opp->has >= target_needs && (!partial_same || opp->has > partial_same->has)) {
                                best_drop = std::move(opp);
                                break;
                            }
                        }
                    }
                }
                if (!best_drop && partial_same) best_drop = std::move(partial_same);
                if (best_drop) {
                    for (const Item& added : drop_items(probe, {*best_drop})) probe_world.add(added);
                    dropped_pin_names.insert(best_drop->pin);
                    added_drop_vias[best_drop->pin] = best_drop->vias;
                    for (const Point pt : best_drop->vias) used_drills[net].push_back(pt);
                    out.extra_drops.push_back(std::move(*best_drop));
                }
            }
        }
        for (const auto& split_entry : split_layers) {
            const int net = split_entry.first;
            const std::vector<std::size_t>& layers_of_net = split_entry.second;
            if (layers_of_net.size() < 2) continue;
            bool layers_valid = true;
            for (const std::size_t layer : layers_of_net)
                if (grids.count(layer) == 0 || islands.count(layer) == 0) layers_valid = false;
            if (!layers_valid) continue;
            double s_max = 0.0;
            for (const std::size_t layer : layers_of_net) {
                const auto found = rail_shares.find({net, layer});
                const double share = found != rail_shares.end() ? found->second : 1.0 / static_cast<double>(layers_of_net.size());
                s_max = std::max(s_max, share);
            }
            s_max = std::clamp(s_max, 0.0, 1.0);
            const ViaKind& kind = via_kind_of(net);
            const NetClass& entry = probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class];
            const Nm closest = kind.drill + probe.rules.hole_spacing;
            const Nm preferred_pitch = std::max(closest, static_cast<Nm>(constants::stitch_pitch.value));
            const Nm margin = landing_margin_of(net);
            std::vector<const Item*> undropped_heavy_smd_pads;
            for (const PourLoad& load : base_loads) {
                if (load.net != net || load.amps == 0 || load.pads.empty()) continue;
                if (vias_for(std::abs(load.amps), kind.drill) <= 1) continue;
                const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
                if (has_tht) continue;
                const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                                      std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
                if (has_drop) continue;
                for (const Item* p : load.pads)
                    if (p->first == p->last) undropped_heavy_smd_pads.push_back(p);
            }
            for (const Item* p : sense_target_pads)
                if (std::find(undropped_heavy_smd_pads.begin(), undropped_heavy_smd_pads.end(), p) == undropped_heavy_smd_pads.end())
                    undropped_heavy_smd_pads.push_back(p);
            std::optional<Box> overlap_bound;
            for (const std::size_t layer : layers_of_net) {
                std::optional<Box> layer_bound;
                for (const Region& region : probe.rules.layers[layer].regions) {
                    if (region.net != net || region.outline.empty()) continue;
                    for (const Point corner : region.outline) {
                        const Box pt{corner.x, corner.y, corner.x, corner.y};
                        layer_bound = layer_bound ? layout::united(*layer_bound, pt) : pt;
                    }
                }
                if (!layer_bound) {
                    overlap_bound.reset();
                    break;
                }
                if (!overlap_bound) {
                    overlap_bound = *layer_bound;
                } else {
                    overlap_bound = Box{std::max(overlap_bound->x0, layer_bound->x0), std::max(overlap_bound->y0, layer_bound->y0),
                                        std::min(overlap_bound->x1, layer_bound->x1), std::min(overlap_bound->y1, layer_bound->y1)};
                }
            }
            if (!overlap_bound || overlap_bound->x0 > overlap_bound->x1 || overlap_bound->y0 > overlap_bound->y1 || lattice.columns <= 0 || lattice.rows <= 0) continue;
            const std::int64_t c0 = std::max<std::int64_t>(0, (overlap_bound->x0 - lattice.origin.x) / lattice.cell);
            const std::int64_t c1 = std::min(lattice.columns - 1, (overlap_bound->x1 - lattice.origin.x) / lattice.cell);
            const std::int64_t r0 = std::max<std::int64_t>(0, (overlap_bound->y0 - lattice.origin.y) / lattice.cell);
            const std::int64_t r1 = std::min(lattice.rows - 1, (overlap_bound->y1 - lattice.origin.y) / lattice.cell);
            std::vector<Point> overlap_spots;
            for (std::int64_t r = r0; r <= r1; ++r)
                for (std::int64_t c = c0; c <= c1; ++c) {
                    const Point pt = lattice.centre(c, r);
                    bool holds_all = true;
                    for (const std::size_t layer : layers_of_net)
                        if (!probe.rules.layers[layer].holds(net, pt, margin, &grids.at(layer))) {
                            holds_all = false;
                            break;
                        }
                    if (!holds_all) continue;
                    Item v = via(probe, net, pt);
                    v.owner = planned_stitch;
                    bool hits_undropped_smd = false;
                    for (const Item* smd : undropped_heavy_smd_pads) {
                        if (v.first <= smd->last && smd->first <= v.last &&
                            (apart_from(pt, smd->shape.bound()) < entry.clearance + kind.pad / 2 || !apart(v.shape, smd->shape, entry.clearance))) {
                            hits_undropped_smd = true;
                            break;
                        }
                    }
                    if (hits_undropped_smd) continue;
                    if (!within(v.shape, probe.outline, probe.rules.edge_clearance)) continue;
                    if (!probe_world.clear_of(v)) continue;
                    if (!probe_world.has_pad_mask_dam(v, mask_dam, Nm{0})) continue;
                    bool islands_ok = true;
                    for (const std::size_t layer : layers_of_net)
                        if (islands.at(layer).under(v).empty()) {
                            islands_ok = false;
                            break;
                        }
                    if (islands_ok) overlap_spots.push_back(pt);
                }
            if (overlap_spots.empty()) continue;
            std::vector<Point> preferred_spots, fallback_spots;
            for (const Point pt : overlap_spots) {
                const bool guarded = std::any_of(crowded_guard_boxes.begin(), crowded_guard_boxes.end(), [&](const Box& b) {
                    return pt.x >= b.x0 && pt.x <= b.x1 && pt.y >= b.y0 && pt.y <= b.y1;
                });
                (guarded ? fallback_spots : preferred_spots).push_back(pt);
            }
            const std::vector<Point>& candidate_spots = !preferred_spots.empty() ? preferred_spots : fallback_spots;
            const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
            std::vector<Point> placed_stitches;
            const auto try_stitch = [&](Point spot, Nm min_stitch_gap, Nm vip_inset) -> bool {
                const auto& existing = used_drills[net];
                if (std::any_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return false;
                if (std::any_of(placed_stitches.begin(), placed_stitches.end(), [&](Point prev) { return spacing(spot, prev) < min_stitch_gap; })) return false;
                Item v = via(probe, net, spot);
                v.owner = planned_stitch;
                if (!probe_world.clear_of(v)) return false;
                if (vip_inset > 0 && !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset)) return false;
                if (!foreign_guard.admits(v)) return false;
                probe_world.add(v);
                out.stitches.push_back(std::move(v));
                placed_stitches.push_back(spot);
                used_drills[net].push_back(spot);
                return true;
            };
            const auto stitch_spot_less = [](const std::pair<Nm, Point>& a, const std::pair<Nm, Point>& b) {
                return a.first != b.first ? a.first < b.first : a.second.y != b.second.y ? a.second.y < b.second.y : a.second.x < b.second.x;
            };
            std::vector<const PourLoad*> net_loads;
            for (const PourLoad& load : base_loads)
                if (load.net == net && load.amps != 0) net_loads.push_back(&load);
            std::stable_sort(net_loads.begin(), net_loads.end(), [](const PourLoad* a, const PourLoad* b) { return std::abs(a->amps) > std::abs(b->amps); });
            for (const PourLoad* load : net_loads) {
                const double aux_amps = std::abs(load->amps) * (1.0 - s_max) * constants::stitch_margin.value;
                const std::size_t want = aux_amps > 0.0 ? vias_for(aux_amps, kind.drill) : 0;
                if (want == 0) continue;
                std::optional<Box> anchor_box;
                for (const Item* drill : load->drills)
                    anchor_box = anchor_box ? layout::united(*anchor_box, drill->shape.bound()) : drill->shape.bound();
                for (const Item* pad : load->pads) {
                    const auto added = added_drop_vias.find(pad->owner);
                    if (added != added_drop_vias.end())
                        for (const Point pt : added->second) {
                            const Box b{pt.x, pt.y, pt.x, pt.y};
                            anchor_box = anchor_box ? layout::united(*anchor_box, b) : b;
                        }
                }
                if (!anchor_box)
                    for (const Item* pad : load->pads)
                        anchor_box = anchor_box ? layout::united(*anchor_box, pad->shape.bound()) : pad->shape.bound();
                if (!anchor_box) continue;
                std::vector<std::pair<Nm, Point>> ordered;
                ordered.reserve(candidate_spots.size());
                for (const Point pt : candidate_spots) ordered.emplace_back(apart_from(pt, *anchor_box), pt);
                const std::size_t first_batch = std::min(ordered.size(), std::max(want * static_cast<std::size_t>(stitch_load_sort_mult.value), static_cast<std::size_t>(stitch_sort_batch.value)));
                std::partial_sort(ordered.begin(), ordered.begin() + static_cast<std::ptrdiff_t>(first_batch), ordered.end(), stitch_spot_less);
                std::size_t sorted_count = first_batch;
                std::size_t placed = 0;
                for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                    if (placed >= want) break;
                    for (const Nm min_gap : {preferred_pitch, closest}) {
                        if (placed >= want) break;
                        for (std::size_t idx = 0; idx < ordered.size(); ++idx) {
                            if (placed >= want) break;
                            if (idx == sorted_count) {
                                std::sort(ordered.begin() + static_cast<std::ptrdiff_t>(sorted_count), ordered.end(), stitch_spot_less);
                                sorted_count = ordered.size();
                            }
                            if (try_stitch(ordered[idx].second, min_gap, vip_inset)) ++placed;
                        }
                    }
                }
            }
            Box spot_box{candidate_spots.front().x, candidate_spots.front().y, candidate_spots.front().x, candidate_spots.front().y};
            for (const Point pt : candidate_spots) spot_box = layout::united(spot_box, Box{pt.x, pt.y, pt.x, pt.y});
            const Nm span_x = spot_box.x1 - spot_box.x0, span_y = spot_box.y1 - spot_box.y0;
            const Nm span = std::max(span_x, span_y);
            const Nm corridor_step = static_cast<Nm>(constants::stitch_corridor_step.value);
            if (span > corridor_step) {
                const std::size_t step_count = static_cast<std::size_t>(span / corridor_step);
                const std::size_t target = std::min(step_count, static_cast<std::size_t>(constants::stitch_corridor_cap.value));
                const bool along_x = span_x >= span_y;
                const Nm minor_mid = along_x ? (spot_box.y0 + spot_box.y1) / 2 : (spot_box.x0 + spot_box.x1) / 2;
                for (std::size_t k = 1; k <= target; ++k) {
                    const Nm major_at = along_x ? spot_box.x0 + span_x * static_cast<Nm>(k) / static_cast<Nm>(target + 1)
                                                : spot_box.y0 + span_y * static_cast<Nm>(k) / static_cast<Nm>(target + 1);
                    const Point ideal = along_x ? Point{major_at, minor_mid} : Point{minor_mid, major_at};
                    std::vector<std::pair<Nm, Point>> ordered;
                    ordered.reserve(candidate_spots.size());
                    for (const Point pt : candidate_spots) ordered.emplace_back(spacing(pt, ideal), pt);
                    const std::size_t first_batch = std::min(ordered.size(), static_cast<std::size_t>(stitch_sort_batch.value));
                    std::partial_sort(ordered.begin(), ordered.begin() + static_cast<std::ptrdiff_t>(first_batch), ordered.end(), stitch_spot_less);
                    std::size_t sorted_count = first_batch;
                    bool done = false;
                    for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                        if (done) break;
                        for (const Nm min_gap : {preferred_pitch, closest}) {
                            if (done) break;
                            for (std::size_t idx = 0; idx < ordered.size(); ++idx) {
                                if (idx == sorted_count) {
                                    std::sort(ordered.begin() + static_cast<std::ptrdiff_t>(sorted_count), ordered.end(), stitch_spot_less);
                                    sorted_count = ordered.size();
                                }
                                if (try_stitch(ordered[idx].second, min_gap, vip_inset)) {
                                    done = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    const std::size_t before_added = probe.fixed.size();
    for (Item& item : drop_items(board, out.extra_drops)) probe.fixed.push_back(std::move(item));
    for (const Item& item : out.stitches) probe.fixed.push_back(item);
    std::vector<const Item*> extra_drilled;
    for (std::size_t at = before_added; at < probe.fixed.size(); ++at)
        if (probe.fixed[at].kind == ItemKind::via) extra_drilled.push_back(&probe.fixed[at]);
    std::vector<const Item*> all_drilled;
    for (const Item& item : probe.fixed)
        if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) all_drilled.push_back(&item);
    if (!extra_drilled.empty()) {
        for (const std::size_t layer : planned_layers) {
            std::optional<Islands> carved = islands.at(layer).carved_with(probe, layer, extra_drilled);
            if (carved) islands.at(layer) = std::move(*carved);
            else islands.at(layer) = Islands(probe, layer, all_drilled);
        }
    }
    std::vector<const Item*> final_joined;
    std::map<int, std::vector<Box>> surface_pads;
    for (const Item& item : probe.fixed) {
        if (item.kind == ItemKind::keepout || item.net == no_net) continue;
        if (item.kind == ItemKind::pad && item.first == item.last) surface_pads[item.net].push_back(item.shape.bound());
        if (item.kind == ItemKind::pad || !item.sense) final_joined.push_back(&item);
    }
    const std::vector<PourLoad> all_loads = pour_loads(probe, final_joined);
    std::vector<PourLoad> split_loads;
    for (const PourLoad& load : all_loads)
        if (split_layers.count(load.net) != 0) split_loads.push_back(load);
    const World final_world(probe);
    std::deque<Item> synth_made;
    const Nm seek_reach = static_cast<Nm>(constants::power_seek.value) * cell;
    const Nm step = static_cast<Nm>(constants::current_cell.value);
    const auto snap = [&](Nm value) { return (value >= 0 ? value / step : (value - step + 1) / step) * step; };
    std::vector<char> load_landed(split_loads.size(), 0);
    std::vector<double> load_mag(split_loads.size(), 0);
    for (std::size_t idx = 0; idx < split_loads.size(); ++idx) {
        PourLoad& load = split_loads[idx];
        load_mag[idx] = std::abs(load.amps);
        const std::vector<std::size_t>& layers_of_net = split_layers.at(load.net);
        const ViaKind& kind = via_kind_of(load.net);
        const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
        const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                              std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
        bool any_on_split = false;
        std::size_t non_stitch_drills = 0;
        for (const Item* drill : load.drills) {
            bool on_split = false;
            for (const std::size_t layer : layers_of_net)
                if (drill->first <= layer && layer <= drill->last && grids.count(layer) != 0 &&
                    probe.rules.layers[layer].net_at(centre_of(*drill), &grids.at(layer)) == load.net) {
                    on_split = true;
                    break;
                }
            if (on_split) {
                any_on_split = true;
                if (drill->owner != planned_stitch) ++non_stitch_drills;
            }
        }
        const std::size_t needed_drills = load.amps != 0 ? vias_for(std::abs(load.amps), kind.drill) : 1;
        const bool planted = (has_tht || has_drop) ? any_on_split : (non_stitch_drills >= needed_drills);
        if (planted) {
            load_landed[idx] = 1;
            continue;
        }
        const Nm margin = landing_margin_of(load.net);
        std::map<std::pair<Nm, Nm>, Nm> nearest_map;
        for (const Item* pad : load.pads) {
            const Box bound = pad->shape.bound();
            for (Nm y = snap(bound.y0 - seek_reach); y <= bound.y1 + seek_reach; y += step)
                for (Nm x = snap(bound.x0 - seek_reach); x <= bound.x1 + seek_reach; x += step) {
                    const Nm distance = apart_from({x, y}, bound);
                    if (distance > seek_reach) continue;
                    const auto placed = nearest_map.emplace(std::make_pair(x, y), distance);
                    if (!placed.second) placed.first->second = std::min(placed.first->second, distance);
                }
        }
        std::vector<Spot> legal;
        for (const auto& [key, distance] : nearest_map) {
            const Point pt{key.first, key.second};
            bool holds_any = false;
            for (const std::size_t layer : layers_of_net)
                if (grids.count(layer) != 0 && probe.rules.layers[layer].holds(load.net, pt, margin, &grids.at(layer))) {
                    holds_any = true;
                    break;
                }
            if (holds_any && lands(final_world, surface_pads, rules, load.net, pt, false)) legal.emplace_back(pt, distance);
        }
        if (!legal.empty()) {
            load_landed[idx] = 1;
            Nm nearest = legal.front().second;
            for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
            for (const Spot& spot : legal) {
                if (spot.second > nearest + kind.pad) continue;
                synth_made.push_back(via(probe, load.net, spot.first));
                load.drills.push_back(&synth_made.back());
            }
        }
    }
    for (std::size_t idx = 0; idx < split_loads.size(); ++idx) {
        if (load_landed[idx] || split_loads[idx].amps == 0 || split_loads[idx].pads.empty()) continue;
        std::optional<std::size_t> onto;
        Nm best_dist = 0;
        for (std::size_t other = 0; other < split_loads.size(); ++other) {
            if (!load_landed[other] || split_loads[other].net != split_loads[idx].net) continue;
            for (const Item* mine : split_loads[idx].pads)
                for (const Item* theirs : split_loads[other].pads) {
                    const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                    if (onto && away >= best_dist) continue;
                    onto = other;
                    best_dist = away;
                }
        }
        if (!onto) continue;
        PourLoad& target = split_loads[*onto];
        target.amps += split_loads[idx].amps;
        load_mag[*onto] += load_mag[idx];
        target.pins.insert(target.pins.end(), split_loads[idx].pins.begin(), split_loads[idx].pins.end());
        if (std::abs(target.amps) <= load_mag[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
        split_loads[idx].amps = 0;
    }
    std::vector<const Islands*> island_ptrs;
    island_ptrs.reserve(planned_layers.size());
    for (const std::size_t layer : planned_layers) island_ptrs.push_back(&islands.at(layer));
    out.findings = judge_pours_stack(probe, planned_layers, island_ptrs, split_loads, all_drilled);
    for (const auto& [net, layers_of_net] : split_layers) {
        std::vector<const PourLoad*> feeds, draws;
        double fed = 0.0, drawn = 0.0;
        for (const PourLoad& load : split_loads) {
            if (load.net != net || load.amps == 0) continue;
            if (load.amps > 0) {
                feeds.push_back(&load);
                fed += std::abs(load.amps);
            } else {
                draws.push_back(&load);
                drawn += std::abs(load.amps);
            }
        }
        const double demand = std::min(fed, drawn);
        std::vector<const Item*> net_stitches;
        for (std::size_t at = before_added; at < probe.fixed.size(); ++at)
            if (probe.fixed[at].kind == ItemKind::via && probe.fixed[at].net == net && probe.fixed[at].owner == planned_stitch) net_stitches.push_back(&probe.fixed[at]);
        const auto box_of_side = [](const std::vector<const PourLoad*>& side) {
            std::optional<Box> box;
            for (const PourLoad* load : side) {
                for (const Item* drill : load->drills) box = box ? layout::united(*box, drill->shape.bound()) : drill->shape.bound();
                for (const Item* pad : load->pads) box = box ? layout::united(*box, pad->shape.bound()) : pad->shape.bound();
            }
            return box;
        };
        const std::optional<Box> feed_box = box_of_side(feeds), draw_box = box_of_side(draws);
        for (const std::size_t layer : layers_of_net) {
            if (islands.count(layer) == 0) {
                out.achieved_ratios[{net, layer}] = 0.0;
                continue;
            }
            const bool is_inner = layer > 0 && layer + 1 < probe.rules.layers.size();
            const Nm full_needs = probe.rules.layers[layer].copper > 0 ? width_for(demand, probe.rules.layers[layer].copper, is_inner) : 0;
            if (demand <= 0.0 || full_needs <= 0) {
                out.achieved_ratios[{net, layer}] = 1.0;
                continue;
            }
            const Islands& layer_islands = islands.at(layer);
            std::map<std::size_t, std::vector<const Item*>> from_by_island, to_by_island;
            for (const PourLoad* load : feeds)
                for (const Item* drill : load->drills)
                    if (drill->first <= layer && layer <= drill->last)
                        for (const std::size_t isl : layer_islands.under(*drill)) from_by_island[isl].push_back(drill);
            for (const PourLoad* load : draws)
                for (const Item* drill : load->drills)
                    if (drill->first <= layer && layer <= drill->last)
                        for (const std::size_t isl : layer_islands.under(*drill)) to_by_island[isl].push_back(drill);
            const bool need_from = from_by_island.empty(), need_to = to_by_island.empty();
            if ((need_from || need_to) && feed_box && draw_box) {
                for (const Item* st : net_stitches) {
                    const Point pt = centre_of(*st);
                    const Nm df = apart_from(pt, *feed_box), dd = apart_from(pt, *draw_box);
                    for (const std::size_t isl : layer_islands.under(*st)) {
                        if (need_from && df <= dd) from_by_island[isl].push_back(st);
                        else if (need_to && dd < df) to_by_island[isl].push_back(st);
                    }
                }
            }
            Nm best_has = 0;
            for (const auto& [isl, from_items] : from_by_island) {
                const auto to_it = to_by_island.find(isl);
                if (to_it == to_by_island.end() || from_items.empty() || to_it->second.empty()) continue;
                const Nm has = layer_islands.width_between(isl, from_items, to_it->second, full_needs);
                best_has = std::max(best_has, has);
            }
            out.achieved_ratios[{net, layer}] = std::clamp(static_cast<double>(best_has) / static_cast<double>(full_needs), 0.0, 1.0);
        }
    }
    return out;
}

std::vector<Item> drop_items(const Board& board, const std::vector<PinDrop>& drops) {
    std::vector<Item> out;
    for (const PinDrop& drop : drops) {
        if (drop.vias.empty()) throw RouteError("route: a planned drop of " + drop.pin + " has no vias");
        for (const auto& [a, b] : drop.pad_stubs) {
            const Nm stub_w = drop.pad_stub_width > 0 ? drop.pad_stub_width : drop.width;
            out.push_back(Item{ItemKind::track, drop.net, drop.pad_face, drop.pad_face, capsule(a, b, (stub_w + 1) / 2), 0, planned_drop, 0});
        }
        const Nm radius = (drop.width + 1) / 2;
        if (drop.path.size() >= 2) {
            for (std::size_t idx = 0; idx + 1 < drop.path.size(); ++idx) {
                const Nm seg_w = idx < drop.widths.size() && drop.widths[idx] > 0 ? drop.widths[idx] : drop.width;
                out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.path[idx], drop.path[idx + 1], (seg_w + 1) / 2), 0, planned_drop, 0});
            }
        } else {
            out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.from, drop.vias.back(), radius), 0, planned_drop, 0});
        }
        for (const Point at : drop.vias) {
            Item made = via(board, drop.net, at);
            made.owner = planned_drop;
            out.push_back(std::move(made));
        }
    }
    return out;
}

Nm missing_copper(const PowerPlan& plan) {
    Nm sum = 0;
    for (const RailReport& rail : plan.rails) sum += std::max<Nm>(0, rail.needed - rail.corridor);
    return sum;
}

bool PowerPlan::ample() const {
    return std::all_of(rails.begin(), rails.end(), [](const RailReport& rail) { return rail.needed == 0; });
}

std::string PowerPlan::summary(const Board& board) const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    const double square = layout::constants::nano_scale.value * layout::constants::nano_scale.value;
    double covered = 0;
    for (const RailReport& rail : rails) covered += rail.area;
    const double whole = static_cast<double>(board.outline.x1 - board.outline.x0) * static_cast<double>(board.outline.y1 - board.outline.y0);
    out << "POWER LAYER " << board.rules.layers[layer].name << ": " << rails.size() << " rails in " << regions.size() << " regions over " << covered / square << " mm2 ("
        << (whole > 0 ? covered / whole * 100 : 0) << "% of the board)\n";
    std::size_t pins = 0, joined = 0;
    for (const RailReport& rail : rails) {
        pins += rail.pins;
        joined += rail.joined;
    }
    out << "  " << joined << " of " << pins << " rail pins over their own copper; cells two rails wanted, round by round:";
    for (const std::size_t count : disputed) out << " " << count;
    out << "\n  each rail is measured as the route check measures routed copper, from the vias the router will drop at its pins, against the width its current needs\n";
    for (const RailReport& rail : rails) {
        out << "  " << board.nets[static_cast<std::size_t>(rail.net)].name << ": " << rail.area / square << " mm2 in " << rail.regions << " regions, " << rail.joined << " of " << rail.pins
            << " pins over its copper; ";
        out << std::setprecision(3);
        if (rail.current > 0) out << "up to " << rail.current << " A in one place";
        else if (rail.stated > 0) out << rail.stated << " A stated, none of it laid across its copper";
        else out << "no pin current stated, corridors at the least width";
        if (rail.needed == 0 && (rail.current > 0 || rail.stated > 0)) out << ", copper wide enough for it everywhere, measured as the check measures routed copper from where its pins' vias can land";
        else if (rail.needed > 0)
            out << "; TOO NARROW at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y) << ": " << layout::to_mm(rail.corridor) << " mm where " << layout::to_mm(rail.needed)
                << " mm is needed";
        for (const std::string& finding : rail.findings) out << "; " << finding;
        out << std::setprecision(1);
        if (!rail.stranded.empty()) {
            out << "; left for tracks:";
            for (const std::string& name : rail.stranded) out << " " << name;
        }
        if (!rail.sensing.empty()) {
            out << "; copper kept clear of the sense pins:";
            for (const std::string& name : rail.sensing) out << " " << name;
        }
        out << "\n";
    }
    for (const auto& [tight, other] : pushes)
        out << "  " << board.nets[static_cast<std::size_t>(tight)].name << " was too narrow for its current and took one cell along its whole boundary with " << board.nets[static_cast<std::size_t>(other)].name
            << ", which keeps the width its own current needs\n";
    return out.str();
}

}
