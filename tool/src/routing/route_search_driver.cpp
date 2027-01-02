#include "route_search_internal.hpp"

namespace schgen::route {

namespace search_detail {

namespace {

constexpr NamedConstant pair_spurn_base_mult{"pair_spurn_base_mult", 1.5, "ratio", "policy",
    "initial multiplier applied to pair_spurn_radius when a coupled spine endpoint is spurned on retry"};
constexpr NamedConstant pair_spurn_retry_step{"pair_spurn_retry_step", 0.5, "ratio", "policy",
    "incremental multiplier added to pair_spurn_radius per repeated failure near the same pair end so retries escape the blocked side of an IC"};
constexpr NamedConstant pair_spurn_reach_cap{"pair_spurn_reach_cap", 0.85, "ratio", "policy",
    "maximum fraction of end_reach that a widened spurn radius may exclude around one failed endpoint"};
constexpr NamedConstant fine_pitch_margin_nm{"fine_pitch_margin_nm", 2000000, "nm", "policy",
    "maximum search window margin permitted for sub-lattice fine-pitch retries so local breakout probes remain tightly bounded"};
constexpr NamedConstant fine_pitch_budget{"fine_pitch_budget", 25000, "points", "policy",
    "maximum lattice point budget permitted for sub-lattice fine-pitch retries"};
constexpr NamedConstant fine_pitch_max_span_nm{"fine_pitch_max_span_nm", 6000000, "nm", "policy",
    "maximum source-to-goal Manhattan span eligible for quarter-lattice fine-pitch fallback search"};
constexpr NamedConstant fine_soft_clear_budget{"fine_soft_clear_budget", 30000, "points", "policy",
    "upper search budget for bounded half-lattice clear probes triggered when full-lattice soft negotiation search only found a crossing path"};
constexpr NamedConstant fine_exhausted_max_span_nm{"fine_exhausted_max_span_nm", 12000000, "nm", "policy",
    "maximum source-to-goal Manhattan span eligible for a bounded half-lattice fallback even after full-lattice budget exhaustion"};
[[maybe_unused]] constexpr std::array route_search_driver_local_registry{
    pair_spurn_base_mult, pair_spurn_retry_step, pair_spurn_reach_cap,
    fine_pitch_margin_nm, fine_pitch_budget, fine_pitch_max_span_nm,
    fine_soft_clear_budget, fine_exhausted_max_span_nm};

Nm span_of(const World& world, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    Box box = world.item(sources.front()).shape.bound();
    for (const std::size_t id : sources) box = layout::united(box, world.item(id).shape.bound());
    for (const std::size_t id : goals) box = layout::united(box, world.item(id).shape.bound());
    return (box.x1 - box.x0) + (box.y1 - box.y0);
}

std::vector<double> build_guide_field(const World& world, const SearchSetup& setup, int net,
                                      const std::vector<std::size_t>& goals, const std::pair<Point, std::size_t>* spot) {
    const std::vector<std::uint32_t>* way = setup.guide->way_of(net);
    if (way == nullptr) return {};
    const Board& board = world.board();
    std::vector<char> usable;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
        if (layer < setup.guide->slot_of.size() && setup.guide->slot_of[layer] >= 0)
            usable.push_back(board.routable(net, layer) ? 1 : 0);
    std::vector<std::uint32_t> ends;
    for (const std::size_t id : goals) {
        const Item& item = world.item(id);
        const Box bound = item.shape.bound();
        for (std::size_t layer = item.first; layer <= item.last; ++layer)
            if (const std::optional<std::uint32_t> node = setup.guide->node_of({(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2}, layer))
                ends.push_back(*node);
    }
    if (spot != nullptr)
        if (const std::optional<std::uint32_t> node = setup.guide->node_of(spot->first, spot->second)) ends.push_back(*node);
    if (ends.empty()) return {};
    return setup.guide->to_go(*way, ends, usable, static_cast<double>(setup.via) / static_cast<double>(setup.guide->cell));
}

bool populate_spot_goals(Search& engine, const SearchSetup& setup, const std::pair<Point, std::size_t>& spot,
                         std::unordered_set<Key>& wanted, std::vector<Cell>& goal_cells) {
    wanted.clear();
    goal_cells.clear();
    const Box& outline = engine.outline();
    const Nm reach = engine.width() / 2;
    for (Nm x = spot.first.x - reach; x <= spot.first.x + reach + setup.pitch; x += setup.pitch)
        for (Nm y = spot.first.y - reach; y <= spot.first.y + reach + setup.pitch; y += setup.pitch) {
            const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, spot.second};
            if (length_of(engine.point(cell), spot.first) <= static_cast<double>(reach) && engine.open_cell(cell)) {
                wanted.insert(cell_key(cell));
                goal_cells.push_back(cell);
            }
        }
    return !wanted.empty();
}

bool point_in_pair_gate(Point at, const PairGate& gate, Nm offset, double run) {
    const double along = (static_cast<double>(at.x - gate.inner.x) * static_cast<double>(gate.outer.x - gate.inner.x) +
                          static_cast<double>(at.y - gate.inner.y) * static_cast<double>(gate.outer.y - gate.inner.y)) / run;
    if (along < 0 || along > run) return false;
    const auto held_in = [&](Point track) {
        for (const Box& box : {gate.first_lane, gate.second_lane})
            if (track.x >= box.x0 && track.x <= box.x1 && track.y >= box.y0 && track.y <= box.y1) return true;
        return false;
    };
    const double out_x = static_cast<double>(gate.outer.x - gate.inner.x) / run;
    const double out_y = static_cast<double>(gate.outer.y - gate.inner.y) / run;
    const Point aside{static_cast<Nm>(std::llround(-out_y * static_cast<double>(offset))),
                      static_cast<Nm>(std::llround(out_x * static_cast<double>(offset)))};
    return held_in({at.x + aside.x, at.y + aside.y}) && held_in({at.x - aside.x, at.y - aside.y});
}

bool hits_foreign_fixed_pad(const World& world, int net, int partner, Point a, Point b, std::size_t on, Nm radius) {
    const std::size_t fixed_count = world.board().fixed.size();
    const Item probe{ItemKind::track, net, on, on, capsule(a, b, radius), 0, {}, 0};
    bool blocked = false;
    world.each_meeting(probe, [&](std::size_t id) -> bool {
        if (id >= fixed_count) return true;
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net == net || other.net == partner) return true;
        blocked = true;
        return false;
    });
    return blocked;
}

bool clear_of_fixed_wall(const World& world, int net, const PairShape& shape, Point first_tip, Point second_tip, Point at, std::size_t on) {
    const double dx = static_cast<double>(first_tip.x - second_tip.x);
    const double dy = static_cast<double>(first_tip.y - second_tip.y);
    const double dist = std::hypot(dx, dy);
    Point first_at = at;
    Point second_at = at;
    if (dist > 0.0) {
        const Nm ox = static_cast<Nm>(std::llround(dx / dist * static_cast<double>(shape.offset)));
        const Nm oy = static_cast<Nm>(std::llround(dy / dist * static_cast<double>(shape.offset)));
        first_at = {at.x + ox, at.y + oy};
        second_at = {at.x - ox, at.y - oy};
    }
    const Nm radius = std::max<Nm>(1, shape.track_half);
    return !hits_foreign_fixed_pad(world, net, shape.partner, first_tip, first_at, on, radius) &&
           !hits_foreign_fixed_pad(world, net, shape.partner, second_tip, second_at, on, radius);
}

std::vector<Cell> collect_spine_end_cells(const World& world, Search& engine, const SearchSetup& setup, int net, const PairShape& shape,
                                          Point centre, Point first_tip, Point second_tip, const std::vector<std::size_t>& on_layers,
                                          const PairGate& gate, Nm end_reach, double spurn_rad, std::unordered_set<Key>& gated) {
    std::vector<Cell> cells;
    const Box& outline = engine.outline();
    const double run = gate.held ? length_of(gate.inner, gate.outer) : 0;
    Box scan{centre.x - end_reach, centre.y - end_reach, centre.x + end_reach, centre.y + end_reach};
    if (gate.held)
        scan = {std::min(gate.first_lane.x0, gate.second_lane.x0), std::min(gate.first_lane.y0, gate.second_lane.y0),
                std::max(gate.first_lane.x1, gate.second_lane.x1), std::max(gate.first_lane.y1, gate.second_lane.y1)};
    const auto collect = [&](int mode) {
        for (const std::size_t on : on_layers)
            for (Nm x = scan.x0; x <= scan.x1 + setup.pitch; x += setup.pitch)
                for (Nm y = scan.y0; y <= scan.y1 + setup.pitch; y += setup.pitch) {
                    const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, on};
                    const Point at = engine.point(cell);
                    const bool lined = gate.held && point_in_pair_gate(at, gate, shape.offset, run);
                    const bool inside = gate.held ? lined : length_of(at, centre) <= static_cast<double>(end_reach);
                    if (!inside || engine.barred(cell) || !engine.open_cell(cell)) continue;
                    const bool spurned = std::any_of(setup.spurned.begin(), setup.spurned.end(),
                                                     [&](Point spot) { return length_of(at, spot) <= spurn_rad; });
                    if (spurned) continue;
                    if (mode == 0 && (!engine.in_sight(net, first_tip, at, on) || !engine.in_sight(shape.partner, second_tip, at, on)))
                        continue;
                    if (mode == 1 && !clear_of_fixed_wall(world, net, shape, first_tip, second_tip, at, on))
                        continue;
                    cells.push_back(cell);
                    if (lined) gated.insert(cell_key(cell));
                }
    };
    collect(0);
    if (cells.empty()) collect(1);
    if (cells.empty()) collect(2);
    return cells;
}

double widened_spurn_radius(const SearchSetup& setup, Point centre, Nm reach, Nm end_reach) {
    const double base = static_cast<double>(std::min(reach, static_cast<Nm>(constants::pair_spurn_radius.value)));
    std::size_t local_spurns = 0;
    const double near_lim = static_cast<double>(end_reach) + base;
    for (const Point spot : setup.spurned)
        if (length_of(spot, centre) <= near_lim) ++local_spurns;
    if (local_spurns == 0) return base;
    const double mult = pair_spurn_base_mult.value + static_cast<double>(local_spurns - 1) * pair_spurn_retry_step.value;
    return std::min(base * mult, static_cast<double>(end_reach) * pair_spurn_reach_cap.value);
}

std::size_t spine_search_budget(const SearchSetup& setup, Point from, Point to) {
    const std::size_t budget_floor = static_cast<std::size_t>(constants::pair_budget_floor.value);
    const std::size_t budget_cap = static_cast<std::size_t>(constants::pair_budget.value);
    const double scaled = static_cast<double>(budget_floor) * length_of(from, to) / constants::lane_length.value;
    std::size_t budget = std::clamp(static_cast<std::size_t>(std::llround(scaled)), budget_floor, budget_cap);
    if (setup.budget > 0 && setup.budget < static_cast<std::size_t>(constants::search_budget.value))
        return std::min(budget, setup.budget);
    if (setup.budget > budget) return std::min(setup.budget, budget_cap);
    return budget;
}

std::unique_ptr<Search> make_spine_engine(const World& world, SearchSetup& wide, int net, const PairShape& shape,
                                          const PairTips& tips, Point from, Point to, Nm far_spread) {
    std::vector<Lane> saved_lanes;
    saved_lanes.swap(wide.lanes);
    auto eng = std::make_unique<Search>(world, wide, net, true);
    saved_lanes.swap(wide.lanes);
    eng->as_spine(shape);
    eng->orient({tips.near_first.x - tips.near_second.x, tips.near_first.y - tips.near_second.y},
                {tips.far_first.x - tips.far_second.x, tips.far_first.y - tips.far_second.y});
    eng->toll_ends(from, to);
    eng->swing_within(2 * far_spread);
    return eng;
}

std::optional<Path> run_spine_on_window(Search& engine, const SearchSetup& setup, Point to,
                                        const std::vector<Cell>& starts, const std::vector<Cell>& ends) {
    FlatGrid grid;
    if (engine.can_run_spine_flat(starts, ends, grid)) return engine.run_spine_flat(starts, ends);
    std::unordered_set<Key> wanted;
    for (const Cell& cell : ends) wanted.insert(cell_key(cell));
    const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
    const auto estimate = [&](const Cell& cell) -> std::int64_t {
        const Point at = engine.point(cell);
        const std::int64_t dx = std::abs(at.x - to.x) / setup.pitch, dy = std::abs(at.y - to.y) / setup.pitch;
        return straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
    };
    return engine.run(starts, goal, estimate);
}

}

SearchResult search_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources,
                         const std::vector<std::size_t>& goals, bool guarded, const std::pair<Point, std::size_t>* spot) {
    Search engine(world, setup, net, guarded);
    if (spot != nullptr) engine.allow_outer_transit();
    if (spot != nullptr && (setup.surface || (setup.sense.empty() && net_carries_plane(world.board(), net))))
        engine.stay_flat();
    std::vector<Cell> starts;
    Box span = world.item(sources.front()).shape.bound();
    for (const std::size_t id : sources)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    for (const std::size_t id : goals)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    if (spot != nullptr) {
        const Board& board = world.board();
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
        const Nm spot_w = entry.pair_width > 0 ? entry.pair_width : board.rules.least_track;
        engine.neck_at(Item{ItemKind::pad, net, spot->second, spot->second, disc(spot->first, std::max<Nm>(1, spot_w / 2)), 0, {}, 0});
    }
    engine.index_stubs(sources);
    for (const std::size_t id : sources) {
        const Item& src = world.item(id);
        std::vector<Cell> cells = engine.cells_on(src);
        if (src.kind == ItemKind::pad && cells.size() > 1) {
            const Box pb = src.shape.bound();
            const Point ctr{(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2};
            std::stable_sort(cells.begin(), cells.end(), [&](const Cell& a, const Cell& b) {
                const Point pa = engine.point(a), pb_pt = engine.point(b);
                const Nm dax = std::abs(pa.x - ctr.x), day = std::abs(pa.y - ctr.y);
                const Nm dbx = std::abs(pb_pt.x - ctr.x), dby = std::abs(pb_pt.y - ctr.y);
                return std::make_pair(std::min(dax, day), dax + day) < std::make_pair(std::min(dbx, dby), dbx + dby);
            });
        }
        starts.insert(starts.end(), cells.begin(), cells.end());
        span = layout::united(span, src.shape.bound());
    }
    std::vector<Cell> goal_cells;
    std::unordered_set<Key> wanted;
    std::vector<Box> targets;
    for (const std::size_t id : goals) {
        for (const Cell& cell : engine.cells_on(world.item(id))) {
            wanted.insert(cell_key(cell));
            goal_cells.push_back(cell);
        }
        targets.push_back(world.item(id).shape.bound());
        span = layout::united(span, world.item(id).shape.bound());
    }
    if (spot != nullptr) {
        targets.push_back({spot->first.x, spot->first.y, spot->first.x, spot->first.y});
        span = layout::united(span, targets.back());
    }
    if (starts.empty() || (spot == nullptr && wanted.empty())) return engine.result(std::nullopt);
    const bool ignore_guide = setup.off_plane && net_carries_plane(world.board(), net);
    if (setup.guide != nullptr && !ignore_guide)
        if (const std::optional<Box> way = setup.guide->extent_of(net)) span = layout::united(span, *way);
    const std::vector<double> field = (setup.guide != nullptr && !ignore_guide) ? build_guide_field(world, setup, net, goals, spot) : std::vector<double>{};
    std::unordered_map<Key, std::int64_t> nearest;
    const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
    const auto estimate = [&](const Cell& cell) -> std::int64_t {
        const Point at = engine.point(cell);
        const auto [known, fresh] = nearest.try_emplace(cell_key({cell.column, cell.row, 0}), -1);
        if (fresh)
            for (const Box& target : targets) {
                const std::int64_t dx = std::max<Nm>({target.x0 - at.x, at.x - target.x1, 0}) / setup.pitch;
                const std::int64_t dy = std::max<Nm>({target.y0 - at.y, at.y - target.y1, 0}) / setup.pitch;
                const std::int64_t value = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
                if (known->second < 0 || value < known->second) known->second = value;
            }
        std::int64_t best = known->second;
        if (!field.empty())
            if (const std::optional<std::uint32_t> node = setup.guide->node_of(at, cell.layer)) {
                const double coarse = field[*node] - 2;
                if (coarse > 0 && std::isfinite(coarse))
                    best = std::max(best, static_cast<std::int64_t>(coarse * static_cast<double>(setup.guide->cell) / static_cast<double>(setup.pitch)) * straight);
            }
        return best;
    };
    const bool try_corridor = setup.guide != nullptr && setup.guide->way_of(net) != nullptr && !setup.guide->way_of(net)->empty() &&
                              !setup.off_plane && setup.soft_from == 0 && spot == nullptr && !setup.narrowest &&
                              setup.history == nullptr && setup.tolls == nullptr && setup.shun.empty() && setup.spurned.empty();
    if (try_corridor) {
        engine.set_window(grown_within(span, setup.margin, engine.outline()));
        const std::size_t corr_budget = std::max<std::size_t>(1, setup.budget / static_cast<std::size_t>(constants::corridor_share.value));
        if (auto found = engine.run_flat(starts, goal_cells, targets, field, true, corr_budget)) return engine.result(std::move(found));
    }
    Nm margin = setup.margin;
    for (std::size_t rounds = 1;; ++rounds) {
        const Box window = grown_within(span, margin, engine.outline());
        engine.set_window(window);
        if (spot != nullptr && !populate_spot_goals(engine, setup, *spot, wanted, goal_cells)) return engine.result(std::nullopt);
        FlatGrid grid;
        if (engine.can_run_flat(starts, goal_cells, grid)) {
            if (auto found = engine.run_flat_grid(std::move(grid), starts, goal_cells, targets, field, false, setup.budget))
                return engine.result(std::move(found));
        } else {
            if (auto found = engine.run(starts, goal, estimate)) return engine.result(std::move(found));
        }
        if (engine.exhausted() || covers(window, engine.outline())) return engine.result(std::nullopt);
        if (setup.margin_rounds > 0 && rounds >= setup.margin_rounds) return engine.result(std::nullopt);
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

bool sound_path(const World& world, const SearchSetup& setup, const Path& path) {
    std::vector<std::size_t> hits;
    return std::none_of(path.items.begin(), path.items.end(), [&](const Item& item) {
        if (setup.soft_from == 0) {
            if (world.conflict(item)) return true;
        } else {
            world.conflicts_into(item, hits);
            for (const std::size_t id : hits)
                if (id < setup.soft_from || std::binary_search(setup.firm.begin(), setup.firm.end(), id))
                    return true;
        }
        for (const std::size_t id : setup.shun) {
            if (!world.present(id)) continue;
            const Item& other = world.item(id);
            if (other.first <= item.last && item.first <= other.last && touching(item.shape, other.shape)) return true;
        }
        return false;
    });
}

Nm effective_track_width(const World& world, const SearchSetup& setup, int net) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    Nm width = std::max({entry.track, net_entry.min_track, setup.min_track, fab_track_floor(board, entry)});
    if (setup.amps > 0 && setup.sense.empty()) {
        Nm least = 0;
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
            if (!board.routable(net, layer)) continue;
            if (setup.surface && layer != 0 && layer + 1 != board.rules.layers.size()) continue;
            const Nm needed = std::max(width, width_for(setup.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size()));
            least = least == 0 ? needed : std::min(least, needed);
        }
        if (least > width) width = least;
    }
    return width;
}

std::uint64_t board_flat_slots(const World& world, int net, Nm pitch, bool single_layer) {
    const Board& board = world.board();
    std::uint64_t routable_layers = 0;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
        if (board.routable(net, layer)) ++routable_layers;
    if (routable_layers == 0) return 0;
    if (single_layer) routable_layers = 1;
    const std::int64_t min_col = floor_div(0, pitch) - 1;
    const std::int64_t max_col = floor_div(board.outline.x1 - board.outline.x0, pitch) + 1;
    const std::int64_t min_row = floor_div(0, pitch) - 1;
    const std::int64_t max_row = floor_div(board.outline.y1 - board.outline.y0, pitch) + 1;
    if (max_col < min_col || max_row < min_row) return 0;
    const std::uint64_t cols = static_cast<std::uint64_t>(max_col - min_col + 1);
    const std::uint64_t rows = static_cast<std::uint64_t>(max_row - min_row + 1);
    return cols * rows * routable_layers;
}

SearchSetup pitched_setup(const World& world, const SearchSetup& setup, int net,
                          const std::vector<std::size_t>* sources,
                          const std::vector<std::size_t>* goals) {
    if (!setup.sense.empty() || setup.narrowest) return setup;
    const Nm width = effective_track_width(world, setup, net);
    if (width < static_cast<Nm>(constants::wide_pitch_floor.value)) return setup;
    SearchSetup coarse = setup;
    coarse.pitch = std::max(setup.pitch, std::min<Nm>(width / 2, static_cast<Nm>(constants::wide_pitch_cap.value)));
    if (coarse.pitch <= setup.pitch) return setup;
    const auto has_fine_pad = [&](const std::vector<std::size_t>* ids) {
        if (ids == nullptr) return false;
        for (const std::size_t id : *ids) {
            const Item& item = world.item(id);
            if (item.kind != ItemKind::pad) continue;
            const Box b = item.shape.bound();
            if (std::min(b.x1 - b.x0, b.y1 - b.y0) <= 2 * coarse.pitch) return true;
        }
        return false;
    };
    if (has_fine_pad(sources) || has_fine_pad(goals)) return setup;
    return coarse;
}

SearchSetup fine_pitch_setup(const World& world, const SearchSetup& base, int net, Nm pitch, Nm finest, bool& capped) {
    SearchSetup fine_setup = base;
    fine_setup.pitch = pitch;
    const bool sub_spot = pitch < finest;
    capped = sub_spot || board_flat_slots(world, net, pitch) > static_cast<std::uint64_t>(fine_flat_limit.value);
    if (capped) {
        fine_setup.margin = std::min(fine_setup.margin, static_cast<Nm>(sub_spot ? fine_pitch_margin_nm.value : constants::search_margin.value));
        fine_setup.budget = std::min(fine_setup.budget, static_cast<std::size_t>(sub_spot ? fine_pitch_budget.value : constants::probe_budget.value));
        fine_setup.margin_rounds = 1;
    }
    return fine_setup;
}

void retry_guarded_at_pitch(const World& world, const SearchSetup& setup, const SearchSetup& active, int net,
                            const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals,
                            Nm pitch, Nm finest, SearchResult& guarded) {
    if (guarded.path || guarded.exhausted || active.pitch <= pitch || pitch <= 0) return;
    bool capped = false;
    const SearchSetup fine_setup = fine_pitch_setup(world, active, net, pitch, finest, capped);
    SearchResult fine = search_path(world, fine_setup, net, sources, goals, false);
    if (fine.path && !sound_path(world, fine_setup, *fine.path)) {
        SearchResult fine_guarded = search_path(world, fine_setup, net, sources, goals, true);
        fine_guarded.opened += fine.opened;
        carry_pour_blockers(setup, fine, fine_guarded);
        fine = std::move(fine_guarded);
    }
    fine.opened += guarded.opened;
    if (capped && !fine.path) {
        fine.spot_capped_exhausted = fine.spot_capped_exhausted || fine.exhausted || guarded.spot_capped_exhausted;
        fine.exhausted = false;
    }
    carry_pour_blockers(setup, guarded, fine);
    guarded = std::move(fine);
}

std::optional<SearchResult> try_fine_clear_before_cross(const World& world, const SearchSetup& active, int net,
                                                        const std::vector<std::size_t>& sources,
                                                        const std::vector<std::size_t>& goals, Nm finest,
                                                        SearchResult& exact) {
    if (active.pitch <= finest || finest <= 0) return std::nullopt;
    SearchSetup clear_fine = active;
    clear_fine.pitch = finest;
    clear_fine.soft_from = 0;
    clear_fine.need_blockers = false;
    clear_fine.budget = std::min(clear_fine.budget, static_cast<std::size_t>(fine_soft_clear_budget.value));
    clear_fine.margin_rounds = 1;
    SearchResult hit = search_path(world, clear_fine, net, sources, goals, false);
    exact.opened += hit.opened;
    if (hit.path && sound_path(world, clear_fine, *hit.path)) {
        hit.opened = exact.opened;
        return hit;
    }
    return std::nullopt;
}

SearchResult checked_search(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    SearchSetup active = pitched_setup(world, setup, net, &sources, &goals);
    SearchResult exact = search_path(world, active, net, sources, goals, false);
    if (!exact.path && !exact.exhausted && active.pitch > setup.pitch) {
        active.pitch = setup.pitch;
        SearchResult fine = search_path(world, active, net, sources, goals, false);
        fine.opened += exact.opened;
        carry_pour_blockers(setup, exact, fine);
        exact = std::move(fine);
    }
    const Nm finest = static_cast<Nm>(constants::spot_pitch.value);
    const Nm min_w = effective_track_width(world, setup, net);
    const Nm wide_floor = static_cast<Nm>(constants::wide_pitch_floor.value);
    const bool wide_power_rail = !setup.narrowest && setup.amps > 0 && setup.sense.empty() && min_w >= wide_floor;
    const bool allow_spot = !setup.lattice_only && !wide_power_rail && (setup.narrowest || !setup.sense.empty() || min_w < wide_floor);
    const auto try_fine_pitch = [&](Nm pitch, bool allow_after_exhaust) {
        if (!allow_spot || exact.path || active.pitch <= pitch || pitch <= 0) return;
        if (exact.exhausted && !allow_after_exhaust) return;
        bool capped = false;
        SearchSetup fine_setup = fine_pitch_setup(world, active, net, pitch, finest, capped);
        if (exact.exhausted) {
            capped = true;
            fine_setup.budget = std::min(fine_setup.budget, static_cast<std::size_t>(fine_soft_clear_budget.value));
            fine_setup.margin_rounds = 1;
        }
        SearchResult fine = search_path(world, fine_setup, net, sources, goals, false);
        fine.opened += exact.opened;
        if (capped && !fine.path) {
            fine.spot_capped_exhausted = fine.spot_capped_exhausted || fine.exhausted || exact.spot_capped_exhausted;
            fine.exhausted = exact.exhausted;
        }
        carry_pour_blockers(setup, exact, fine);
        exact = std::move(fine);
        if (exact.path) active = fine_setup;
    };
    const Nm span_nm = span_of(world, sources, goals);
    try_fine_pitch(finest, setup.need_blockers && span_nm <= static_cast<Nm>(fine_exhausted_max_span_nm.value));
    if (setup.soft_from == 0 && span_nm <= static_cast<Nm>(fine_pitch_max_span_nm.value))
        try_fine_pitch(finest >> 1, false);
    if (allow_spot && setup.soft_from != 0 && exact.path && !exact.crossed.empty())
        if (auto clear_hit = try_fine_clear_before_cross(world, active, net, sources, goals, finest, exact))
            return std::move(*clear_hit);
    if (!exact.path) return exact;
    if (sound_path(world, active, *exact.path)) return exact;
    SearchResult guarded = search_path(world, active, net, sources, goals, true);
    guarded.opened += exact.opened;
    carry_pour_blockers(setup, exact, guarded);
    if (allow_spot && !guarded.path && !guarded.exhausted) {
        retry_guarded_at_pitch(world, setup, active, net, sources, goals, finest, finest, guarded);
        if (setup.soft_from == 0 && span_of(world, sources, goals) <= static_cast<Nm>(fine_pitch_max_span_nm.value))
            retry_guarded_at_pitch(world, setup, active, net, sources, goals, finest >> 1, finest, guarded);
    }
    return guarded;
}

}

SearchResult find_spine(const World& world, const SearchSetup& setup, int net, const PairShape& shape, const std::vector<std::size_t>& layers,
                        const std::vector<std::size_t>& far_layers, const PairTips& tips, const PairGate& near_gate, const PairGate& far_gate, Nm reach) {
    const Point from{(tips.near_first.x + tips.near_second.x) / 2, (tips.near_first.y + tips.near_second.y) / 2};
    const Point to{(tips.far_first.x + tips.far_second.x) / 2, (tips.far_first.y + tips.far_second.y) / 2};
    SearchSetup wide = setup;
    wide.need_blockers = false;
    wide.budget = search_detail::spine_search_budget(setup, from, to);
    const std::size_t budget_floor = static_cast<std::size_t>(constants::pair_budget_floor.value);
    const Nm near_reach = std::min(reach * 2 + reach / 2, std::max(reach, static_cast<Nm>(std::llround(length_of(tips.near_first, tips.near_second) / 2)) + reach / 2));
    const Nm far_reach = std::min(reach * 2 + reach / 2, std::max(reach, static_cast<Nm>(std::llround(length_of(tips.far_first, tips.far_second) / 2)) + reach / 2));
    const auto spread = [&](const PairGate& gate, Nm end_reach) {
        return gate.held ? std::max(end_reach, static_cast<Nm>(std::llround(length_of(gate.inner, gate.outer)))) : end_reach;
    };
    const Nm far_spread = spread(far_gate, far_reach);
    std::unique_ptr<search_detail::Search> engine = search_detail::make_spine_engine(world, wide, net, shape, tips, from, to, far_spread);
    const Box span{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    const double near_spurn = search_detail::widened_spurn_radius(setup, from, reach, near_reach);
    const double far_spurn = search_detail::widened_spurn_radius(setup, to, reach, far_reach);
    Nm margin = setup.margin + std::max(spread(near_gate, near_reach), far_spread);
    std::size_t prior_opened = 0;
    bool grew_on_exhaust = false;
    for (;;) {
        const Box window = search_detail::grown_within(span, margin, engine->outline());
        engine->set_window(window);
        std::unordered_set<search_detail::Key> gated_starts, gated_ends;
        const std::vector<search_detail::Cell> starts = search_detail::collect_spine_end_cells(
            world, *engine, setup, net, shape, from, tips.near_first, tips.near_second, layers, near_gate, near_reach, near_spurn, gated_starts);
        const std::vector<search_detail::Cell> ends = search_detail::collect_spine_end_cells(
            world, *engine, setup, net, shape, to, tips.far_first, tips.far_second, far_layers, far_gate, far_reach, far_spurn, gated_ends);
        engine->gate_headings(near_gate.inner != near_gate.outer ? search_detail::heading_of(near_gate.inner, near_gate.outer) : search_detail::undirected,
                              far_gate.inner != far_gate.outer ? search_detail::heading_of(far_gate.outer, far_gate.inner) : search_detail::undirected,
                              std::move(gated_starts), std::move(gated_ends));
        if (starts.empty() || ends.empty()) {
            SearchResult none = engine->result(std::nullopt);
            none.opened += prior_opened;
            none.note = std::string("no clear point within reach and in straight sight of its ") + (starts.empty() ? "first" : "far") + " pads";
            return none;
        }
        if (auto found = search_detail::run_spine_on_window(*engine, setup, to, starts, ends)) {
            SearchResult res = engine->result(std::move(found));
            res.opened += prior_opened;
            return res;
        }
        const bool exhausted = engine->exhausted();
        const bool full_board = search_detail::covers(window, engine->outline());
        if (full_board || (exhausted && (grew_on_exhaust || setup.guide != nullptr || wide.budget < budget_floor))) {
            SearchResult res = engine->result(std::nullopt);
            res.opened += prior_opened;
            return res;
        }
        if (exhausted) {
            grew_on_exhaust = true;
            prior_opened += engine->result(std::nullopt).opened;
            engine = search_detail::make_spine_engine(world, wide, net, shape, tips, from, to, far_spread);
        }
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

}
