#include "route_run_state_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace schgen::route::run_detail {

namespace {

constexpr NamedConstant signal_budget_cap{"signal_budget_cap", 600000, "points", "policy",
    "upper cap on span-scaled per-connection search budget so long cross-board nets do not explode lattice expansions"};
constexpr NamedConstant negotiate_clear_probe_budget{"negotiate_clear_probe_budget", 80000, "points", "policy",
    "maximum lattice point budget spent verifying whether a zero-crossing clear detour exists after a soft negotiation search already found a crossing path"};
[[maybe_unused]] constexpr std::array route_run_state_signal_pick_local_registry{
    signal_budget_cap, negotiate_clear_probe_budget};

bool try_bridge_stub_pts(SignalCtx& ctx, std::size_t layer, Point p_base, Point p_tip,
                         Point t_base, Point t_tip, const std::vector<Point>& pts, Nm rad_floor, Nm use_w,
                         std::vector<std::size_t>& added, double& ortho_len, Nm& ortho_width) {
    if (pts.size() < 2) return false;
    if (dot128(p_base, p_tip, p_tip, pts[1]) < 0) return false;
    if (dot128(t_base, t_tip, t_tip, pts[pts.size() - 2]) < 0) return false;
    const Board& b = ctx.world.board();
    const std::size_t bmark = ctx.world.mark();
    std::vector<std::size_t> laid_seg;
    double len_sum = 0.0;
    Nm lw = 0;
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
        if (pts[k] == pts[k + 1]) continue;
        const Item bridge{ItemKind::track, ctx.job.net, layer, layer,
                          capsule(pts[k], pts[k + 1], (std::max(use_w, rad_floor) + 1) / 2), 0, {}, 0};
        if (!within(bridge.shape, b.outline, b.rules.edge_clearance) || ctx.world.conflict(bridge) ||
            track_crosses_split(b, bridge)) {
            ctx.world.rollback(bmark);
            return false;
        }
        laid_seg.push_back(ctx.world.add(bridge));
        len_sum += length_of(pts[k], pts[k + 1]);
        lw = lw == 0 ? 2 * bridge.shape.radius : std::min(lw, 2 * bridge.shape.radius);
    }
    if (!laid_seg.empty() && load_of(ctx.world, laid_seg, BranchCluster::growing, ctx.load_floor).sound) {
        added = std::move(laid_seg);
        ortho_len = len_sum;
        ortho_width = lw;
        return true;
    }
    ctx.world.rollback(bmark);
    return false;
}

bool try_bridge_stub_widths(SignalCtx& ctx, const StubAxisInfo& sp_info, Point t_tip, Point t_base, Nm pair_r,
                            Nm carry_w, const SearchSetup& loaded, bool use_octilinear,
                            std::vector<std::size_t>& added, double& ortho_len, Nm& ortho_width) {
    const NetClass& net_cls = ctx.world.board().rules.classes[ctx.net_entry.net_class];
    const Nm want_w = std::max({2 * pair_r, net_cls.track, ctx.net_entry.min_track, loaded.min_track, carry_w});
    const Nm min_w = std::max(2 * pair_r, ctx.net_entry.min_track);
    std::vector<Nm> try_ws{want_w};
    if (min_w < try_ws.back()) try_ws.push_back(min_w);
    if (2 * pair_r < try_ws.back()) try_ws.push_back(2 * pair_r);
    for (const Nm w : try_ws) {
        if (!use_octilinear) {
            if (try_bridge_stub_pts(ctx, sp_info.layer, sp_info.base, sp_info.tip, t_base, t_tip,
                                    {sp_info.tip, t_tip}, 2 * pair_r, w, added, ortho_len, ortho_width)) {
                return true;
            }
        } else {
            for (const std::vector<Point>& pts : octilinear_paths(sp_info.tip, t_tip)) {
                if (try_bridge_stub_pts(ctx, sp_info.layer, sp_info.base, sp_info.tip, t_base, t_tip,
                                        pts, 2 * pair_r, w, added, ortho_len, ortho_width)) {
                    return true;
                }
            }
        }
    }
    return false;
}

struct OrthoStubTarget {
    std::optional<Point> best_t_tip, best_t_base, alt_t_tip, alt_t_base;
    Nm best_r = 0;
    Nm alt_r = 0;
};

OrthoStubTarget find_orthogonal_stub_targets(const SignalCtx& ctx, std::size_t pick, const StubAxisInfo& sp_info) {
    OrthoStubTarget res;
    res.best_r = sp_info.radius;
    res.alt_r = sp_info.radius;
    const std::string pick_part = terminal_part(ctx.world, ctx.job, pick);
    double best_d = 0.0, alt_d = 0.0;
    for (std::size_t tidx = 0; tidx < ctx.job.terminals.size(); ++tidx) {
        if (!ctx.connected[tidx]) continue;
        if (ctx.expand_group && (ctx.state.stubs[tidx].size() != 1 ||
                                 std::find(ctx.tree.begin(), ctx.tree.end(), ctx.state.stubs[tidx].front()) == ctx.tree.end())) {
            continue;
        }
        const StubAxisInfo st_info = analyze_straight_stub(ctx.world, ctx.job, ctx.state, tidx);
        if (!st_info.valid || st_info.layer != sp_info.layer || sp_info.horiz != st_info.horiz ||
            sp_info.positive != st_info.positive || sp_info.tip == st_info.tip) {
            continue;
        }
        const double d = length_of(sp_info.tip, st_info.tip);
        if (d > static_cast<double>(2 * ctx.setup.search.neck)) continue;
        const bool aligned = (sp_info.horiz && sp_info.tip.x == st_info.tip.x) ||
                             (sp_info.vert && sp_info.tip.y == st_info.tip.y);
        if (aligned) {
            if (!res.best_t_tip || d < best_d) {
                res.best_t_tip = st_info.tip;
                res.best_t_base = st_info.base;
                best_d = d;
                res.best_r = std::max(sp_info.radius, st_info.radius);
            }
        } else if (!pick_part.empty() && terminal_part(ctx.world, ctx.job, tidx) == pick_part &&
                   d <= constants::power_cap_bridge_reach.value) {
            if (!res.alt_t_tip || d < alt_d) {
                res.alt_t_tip = st_info.tip;
                res.alt_t_base = st_info.base;
                alt_d = d;
                res.alt_r = std::max(sp_info.radius, st_info.radius);
            }
        }
    }
    return res;
}

bool try_bridge_orthogonal_stub(SignalCtx& ctx, std::size_t pick, const std::vector<std::size_t>& pick_members,
                                const SearchSetup& loaded, std::vector<std::size_t>& added,
                                bool& already_joined, double& ortho_len, Nm& ortho_width) {
    if (pick_members.size() != 1) return false;
    const StubAxisInfo sp_info = analyze_straight_stub(ctx.world, ctx.job, ctx.state, pick);
    if (!sp_info.valid) return false;
    const std::size_t self_stub_id = ctx.state.stubs[pick].front();
    const Item tip_touch_probe{ItemKind::track, ctx.job.net, sp_info.layer, sp_info.layer, disc(sp_info.tip, 0), 0, {}, 0};
    const std::vector<std::size_t> held_now = ctx.expand_group ? copper_from(ctx.world, ctx.job.net, ctx.tree)
                                                               : std::vector<std::size_t>{};
    for (const std::size_t tid : ctx.world.meeting(tip_touch_probe)) {
        if (tid == self_stub_id) continue;
        const Item& t_item = ctx.world.item(tid);
        if (t_item.net != ctx.job.net || t_item.kind != ItemKind::track || t_item.first != sp_info.layer ||
            t_item.sense || t_item.shape.count < 2) continue;
        const bool in_tree = ctx.expand_group
                                 ? std::binary_search(held_now.begin(), held_now.end(), tid)
                                 : std::find(ctx.tree.begin(), ctx.tree.end(), tid) != ctx.tree.end();
        if (in_tree && touching(disc(sp_info.tip, 0), capsule(t_item.shape.core[0], t_item.shape.core[1], 0))) {
            already_joined = true;
            return true;
        }
    }
    const OrthoStubTarget tgt = find_orthogonal_stub_targets(ctx, pick, sp_info);
    const Board& b = ctx.world.board();
    const bool ortho_inner = sp_info.layer > 0 && sp_info.layer + 1 < b.rules.layers.size();
    const Nm carry_w = loaded.amps > 0.0 && b.rules.layers[sp_info.layer].copper > 0
                           ? width_for(loaded.amps, b.rules.layers[sp_info.layer].copper, ortho_inner)
                           : Nm{0};
    if (tgt.best_t_tip && try_bridge_stub_widths(ctx, sp_info, *tgt.best_t_tip, *tgt.best_t_base, tgt.best_r,
                                                 carry_w, loaded, false, added, ortho_len, ortho_width)) {
        return true;
    }
    if (tgt.alt_t_tip && try_bridge_stub_widths(ctx, sp_info, *tgt.alt_t_tip, *tgt.alt_t_base, tgt.alt_r,
                                                carry_w, loaded, true, added, ortho_len, ortho_width)) {
        return true;
    }
    return false;
}

bool prefer_outer_signal(const SignalCtx& ctx, const SearchSetup& loaded) {
    const Board& outer_board = ctx.world.board();
    const auto& layers = outer_board.rules.layers;
    const NetClass& net_cls = outer_board.rules.classes[ctx.net_entry.net_class];
    if (!ctx.net_entry.bulk || ctx.whole <= 0.0 || loaded.surface || !loaded.sense.empty() ||
        layers.empty() || layers.front().copper <= 0) {
        return false;
    }
    const Nm outer_need = std::max(net_cls.track, width_for(ctx.whole, layers.front().copper, false));
    for (std::size_t l = 1; l + 1 < layers.size(); ++l) {
        if (outer_board.routable(ctx.job.net, l) && layers[l].copper > 0 &&
            width_for(ctx.whole, layers[l].copper, true) > outer_need) {
            return true;
        }
    }
    return false;
}

void commit_signal_pick(SignalCtx& ctx, const std::vector<std::size_t>& pick_members,
                        const std::vector<std::size_t>& group, const std::vector<std::size_t>& added,
                        double length, std::size_t vias, Nm least_width, bool is_ortho, bool ortho_already_joined) {
    ++ctx.state.outcome.joined;
    ctx.state.outcome.length += length;
    if (!is_ortho) {
        ctx.state.outcome.vias += vias;
        ctx.state.outcome.least_width = ctx.state.outcome.least_width == 0
                                            ? least_width
                                            : std::min(ctx.state.outcome.least_width, least_width);
        ctx.state.items.insert(ctx.state.items.end(), added.begin(), added.end());
        ctx.state.paths.push_back({added, length, vias});
    } else if (!ortho_already_joined && least_width > 0) {
        ctx.state.outcome.least_width = ctx.state.outcome.least_width == 0
                                            ? least_width
                                            : std::min(ctx.state.outcome.least_width, least_width);
        ctx.state.items.insert(ctx.state.items.end(), added.begin(), added.end());
        ctx.state.paths.push_back({added, length, 0});
    }
    ctx.tree.insert(ctx.tree.end(), added.begin(), added.end());
    for (const std::size_t member : pick_members) {
        ctx.tree.insert(ctx.tree.end(), ctx.job.terminals[member].items.begin(), ctx.job.terminals[member].items.end());
        ctx.tree.insert(ctx.tree.end(), ctx.state.stubs[member].begin(), ctx.state.stubs[member].end());
        ctx.connected[member] = 1;
        ctx.reached.push_back(ctx.job.terminals[member].centre);
    }
    if (!is_ortho || ctx.expand_group) {
        ctx.tree.insert(ctx.tree.end(), group.begin(), group.end());
    }
    if (!is_ortho && ctx.rejoining) {
        for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
            if (ctx.connected[index] || !std::binary_search(group.begin(), group.end(), ctx.job.terminals[index].items.front())) {
                continue;
            }
            ctx.connected[index] = 1;
            ctx.reached.push_back(ctx.job.terminals[index].centre);
        }
    }
}

void append_through_or_wall_notes(SignalCtx& ctx, std::size_t pick, const PickAttemptState& attempt,
                                  const SearchResult& probed, const std::vector<int>& through_nets) {
    if (!through_nets.empty()) {
        for (const std::size_t id : probed.crossed) {
            if (ctx.world.present(id) && ctx.world.item(id).net != ctx.job.net) ctx.state.wall_items.push_back(id);
        }
        for (const int net : through_nets) {
            if (std::find(ctx.crossers.begin(), ctx.crossers.end(), net) == ctx.crossers.end()) ctx.crossers.push_back(net);
        }
        ctx.state.through = probed.path;
        ctx.state.outcome.failure += ", shut in by the copper of";
        for (const int net : through_nets) {
            ctx.state.outcome.failure += " " + ctx.world.board().nets[static_cast<std::size_t>(net)].name;
        }
        return;
    }
    ctx.state.outcome.spent = ctx.state.outcome.spent || attempt.slim.exhausted;
    ctx.state.outcome.failure += attempt.slim.exhausted
                                     ? ", and no way found even through routed copper before the budget was spent"
                                     : ", shut in by parts and fixed copper alone";
    Point wall_focus = ctx.job.terminals[pick].centre;
    if ((attempt.found.exhausted || attempt.slim.exhausted) && !ctx.reached.empty()) {
        wall_focus = ctx.reached.front();
        double best_d = length_of(wall_focus, ctx.job.terminals[pick].centre);
        for (const Point& rp : ctx.reached) {
            const double d = length_of(rp, ctx.job.terminals[pick].centre);
            if (d < best_d) {
                best_d = d;
                wall_focus = rp;
            }
        }
    }
    note_walls(ctx.world, attempt.shut ? attempt.wall : attempt.found.blockers, ctx.fixed, ctx.job.net,
               wall_focus, ctx.tally, ctx.state.wall_items);
    if (!attempt.shut && !attempt.slim.blockers.empty()) {
        note_walls(ctx.world, attempt.slim.blockers, ctx.fixed, ctx.job.net, wall_focus, ctx.tally, ctx.state.wall_items);
    }
}

void record_signal_pick_failure(SignalCtx& ctx, std::size_t pick, const SearchSetup& loaded,
                                  const PickAttemptState& attempt, bool fewer) {
    const SearchResult& probed = fewer ? attempt.slim : attempt.found;
    const std::vector<int> through_nets = foreign_nets(ctx.world, ctx.job.net, probed);
    const std::string goal = ctx.world.item(ctx.job.terminals[pick].items.front()).owner;
    std::string joined_at;
    for (const std::size_t id : ctx.tree) {
        if (ctx.world.item(id).kind == ItemKind::pad && joined_at.empty()) joined_at = ctx.world.item(id).owner;
    }
    const std::string ends_named = joined_at.empty() ? goal : goal + " and " + joined_at;
    ctx.state.outcome.failure += (ctx.state.outcome.failure.empty() ? "" : "; ") +
                                 (attempt.found.exhausted ? "search budget spent between " + ends_named
                                  : attempt.walled ? goal + " cannot leave, its search ending where it is enclosed"
                                  : attempt.fenced && !joined_at.empty()
                                      ? "the copper already joined at " + joined_at + " cannot leave toward " + goal +
                                            ", its search ending where it is enclosed"
                                      : "no path between " + ends_named) +
                                 spurned_note(attempt.found.spurned || attempt.slim.spurned);
    const std::size_t gang = loaded.amps > 0.0
                                 ? vias_for(loaded.amps,
                                            ctx.world.board().rules.vias[ctx.world.board().rules.classes[ctx.net_entry.net_class].via].drill)
                                 : 1;
    if (gang > 1) {
        ctx.state.outcome.failure += ", where any layer change of its " + std::to_string(loaded.amps) +
                                     " A needs " + std::to_string(gang) + " vias side by side";
    }
    ctx.state.outcome.spent = ctx.state.outcome.spent || attempt.found.exhausted;
    append_through_or_wall_notes(ctx, pick, attempt, probed, through_nets);
}

bool slim_identical_to_primary(const SignalCtx& ctx, const SearchSetup& primary, const SearchSetup& through) {
    if (!ctx.setup.negotiate || primary.soft_from == 0) return false;
    if (through.min_track != primary.min_track ||
        through.allow_single_bulk_via != primary.allow_single_bulk_via) {
        return false;
    }
    if (primary.narrowest) return true;
    const Board& board = ctx.world.board();
    if (board.rules.classes.empty()) return false;
    const NetClass& entry = board.rules.classes[ctx.net_entry.net_class];
    const Nm signal_track = board.rules.classes.front().track;
    const bool in_pair = std::any_of(board.pairs.begin(), board.pairs.end(),
                                     [&](const std::pair<int, int>& p) { return p.first == ctx.job.net || p.second == ctx.job.net; });
    const bool pair_class_only = entry.pair_width > 0 && entry.pair_width == entry.track;
    const bool wide_power = primary.sense.empty() && !in_pair && !pair_class_only &&
                            (entry.track > signal_track || ctx.net_entry.bulk || primary.min_track > signal_track);
    if (wide_power) return false;
    if (primary.amps > 0.0 && primary.sense.empty()) return false;
    const Nm fab_floor = std::max(board.rules.least_track,
                                  std::min(entry.track, static_cast<Nm>(constants::min_track_floor.value)));
    const Nm base_track = std::max(fab_floor,
                                   !primary.sense.empty()
                                       ? std::min(entry.track, signal_track)
                                       : std::max({entry.track, ctx.net_entry.min_track, primary.min_track}));
    if (base_track >= static_cast<Nm>(constants::wide_pitch_floor.value)) return false;
    const Nm neck_floor = std::max(board.rules.least_track, fab_floor);
    return signal_track <= neck_floor && 2 * ((base_track + 1) / 2) <= neck_floor;
}

bool clear_dead_usable(const SignalCtx& ctx, const SearchSetup& clear_setup) {
    return ctx.clear_dead != nullptr && clear_setup.shun.empty() && clear_setup.spurned.empty() &&
           clear_setup.sense.empty() && !clear_setup.off_plane &&
           clear_setup.lanes.size() == ctx.setup.search.lanes.size();
}

ClearDeadKey make_clear_dead_key(const SignalCtx& ctx, std::size_t pick, const std::vector<std::size_t>& ends,
                                 const std::vector<std::size_t>& goals_now, const SearchSetup& clear_setup) {
    return ClearDeadKey{
        ctx.job.net,
        pick,
        ends,
        goals_now,
        static_cast<std::int64_t>(std::llround(clear_setup.amps * constants::amps_cache_scale.value)),
        clear_setup.min_track,
        clear_setup.pitch,
        clear_setup.margin,
        clear_setup.margin_rounds,
        clear_setup.surface,
        clear_setup.narrowest,
        clear_setup.strict_dam,
        clear_setup.allow_single_bulk_via
    };
}

const ClearDeadEntry* lookup_clear_dead(const SignalCtx& ctx, const ClearDeadKey& key) {
    ClearDeadCache& cache = *ctx.clear_dead;
    const std::size_t we = ctx.world.state_epoch();
    if (cache.world_epoch != we || cache.lanes_epoch != ctx.lanes_epoch) {
        cache.entries.clear();
        cache.world_epoch = we;
        cache.lanes_epoch = ctx.lanes_epoch;
        return nullptr;
    }
    for (const auto& [k, entry] : cache.entries) {
        if (k == key) return &entry;
    }
    return nullptr;
}

bool try_primary_and_outer_routes(SignalCtx& ctx, SignalGoalsCache& goals_cache, std::size_t pick,
                                  const std::vector<std::size_t>& ends, const SearchSetup& loaded,
                                  const SearchSetup& through, PickAttemptState& attempt) {
    std::vector<std::size_t> goals_now;
    if (!ctx.setup.allow_overlap && prefer_outer_signal(ctx, loaded)) {
        SearchSetup surf = ctx.setup.negotiate ? through : loaded;
        surf.surface = true;
        surf.need_blockers = false;
        surf.budget = std::min(surf.budget, static_cast<std::size_t>(outer_surface_probe_budget.value));
        goals_now = goals_cache.goals_for(surf.amps);
        SearchResult surf_res = seek_signal_path(ctx, surf, ends, goals_now, attempt.walled, attempt.fenced);
        if (foreign_nets(ctx.world, ctx.job.net, surf_res).empty() &&
            settle_signal_path(ctx, goals_cache, ends, goals_now, surf, surf_res, attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(surf_res);
            attempt.laid = true;
            return true;
        }
    }
    goals_now = goals_cache.goals_for(loaded.amps);
    SearchSetup primary = ctx.setup.negotiate ? through : loaded;
    attempt.found = seek_signal_path(ctx, primary, ends, goals_now, attempt.walled, attempt.fenced);
    attempt.shut = attempt.walled;
    attempt.wall = attempt.found.blockers;
    attempt.laid = settle_signal_path(ctx, goals_cache, ends, goals_now, primary, attempt.found,
                                      attempt.added, attempt.walled, attempt.fenced);
    attempt.primary_walled = attempt.walled;
    attempt.primary_fenced = attempt.fenced;
    if (!attempt.laid && ctx.setup.negotiate && !ctx.setup.allow_overlap && attempt.found.path) {
        goals_now = goals_cache.goals_for(loaded.amps);
        SearchSetup clear_setup = loaded;
        clear_setup.need_blockers = false;
        clear_setup.budget = std::min(clear_setup.budget, static_cast<std::size_t>(negotiate_clear_probe_budget.value));
        const bool use_cache = clear_dead_usable(ctx, clear_setup);
        std::optional<ClearDeadKey> key;
        if (use_cache) {
            key = make_clear_dead_key(ctx, pick, ends, goals_now, clear_setup);
            if (const ClearDeadEntry* hit = lookup_clear_dead(ctx, *key)) {
                attempt.walled = hit->walled;
                attempt.fenced = hit->fenced;
                return false;
            }
        }
        SearchResult clear = seek_signal_path(ctx, clear_setup, ends, goals_now, attempt.walled, attempt.fenced);
        if (use_cache && !clear.path && !clear.spot_capped_exhausted) {
            ctx.clear_dead->entries.emplace_back(std::move(*key), ClearDeadEntry{attempt.walled, attempt.fenced});
        }
        if (settle_signal_path(ctx, goals_cache, ends, goals_now, clear_setup, clear,
                               attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(clear);
            attempt.laid = true;
        }
    }
    return attempt.laid;
}

bool try_slim_and_tap_routes(SignalCtx& ctx, SignalGoalsCache& goals_cache,
                             const std::vector<std::size_t>& ends, const SearchSetup& loaded,
                             SearchSetup& through, double pick_carried, bool small_single_tap,
                             PickAttemptState& attempt, bool& fewer) {
    const SearchSetup primary = ctx.setup.negotiate ? through : loaded;
    through.narrowest = true;
    through.allow_single_bulk_via = false;
    through.min_track = std::min(through.min_track, ctx.setup.search.min_track);
    std::vector<std::size_t> goals_now;
    if (slim_identical_to_primary(ctx, primary, through)) {
        attempt.slim = attempt.found;
        attempt.walled = attempt.primary_walled;
        attempt.fenced = attempt.primary_fenced;
        fewer = false;
    } else {
        goals_now = goals_cache.goals_for(through.amps);
        attempt.slim = seek_signal_path(ctx, through, ends, goals_now, attempt.walled, attempt.fenced);
        fewer = attempt.slim.path &&
                (!attempt.found.path || (loaded.amps <= 0.0 &&
                                         (!ctx.setup.negotiate ||
                                          foreign_nets(ctx.world, ctx.job.net, attempt.slim).size() <
                                              foreign_nets(ctx.world, ctx.job.net, attempt.found).size())));
        if (settle_signal_path(ctx, goals_cache, ends, goals_now, through, attempt.slim,
                               attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(attempt.slim);
            attempt.laid = true;
            return true;
        }
    }
    const double low_tap_a = low_current_tap_amps.value;
    if (ctx.balanced && ((pick_carried > 0.0 && through.amps > pick_carried) ||
                         (ctx.net_entry.bulk && small_single_tap &&
                          (through.amps >= low_tap_a || through.min_track > ctx.net_entry.min_track)))) {
        SearchSetup tap_through = through;
        tap_through.need_blockers = false;
        tap_through.amps = pick_carried;
        tap_through.min_track = (ctx.net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                    ? std::max(ctx.net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                    : ctx.net_entry.min_track;
        tap_through.narrowest = true;
        goals_now = goals_cache.goals_for(tap_through.amps);
        SearchResult tap_slim = seek_signal_path(ctx, tap_through, ends, goals_now, attempt.walled, attempt.fenced);
        if (settle_signal_path(ctx, goals_cache, ends, goals_now, tap_through, tap_slim,
                               attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(tap_slim);
            attempt.laid = true;
            return true;
        }
    }
    return false;
}

bool try_signal_fallbacks(SignalCtx& ctx, SignalGoalsCache& goals_cache, std::size_t pick,
                          const std::vector<std::size_t>& ends, const SearchSetup& loaded, SearchSetup& through,
                          double pick_carried, bool small_single_tap, bool record_failure, PickAttemptState& attempt) {
    if (try_primary_and_outer_routes(ctx, goals_cache, pick, ends, loaded, through, attempt)) return true;
    bool fewer = false;
    if (try_slim_and_tap_routes(ctx, goals_cache, ends, loaded, through, pick_carried, small_single_tap, attempt, fewer)) {
        return true;
    }
    try_small_pad_escape(ctx, goals_cache, pick, ends, loaded, attempt);
    if (!attempt.laid && ctx.balanced && pick_carried > 0.0 && pick_carried < loaded.amps) {
        SearchSetup esc_loaded = loaded;
        esc_loaded.amps = pick_carried;
        esc_loaded.min_track = (ctx.net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                   ? std::max(ctx.net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                   : ctx.net_entry.min_track;
        if (signal_gang_need(ctx.world.board(), ctx.net_entry, esc_loaded) <
            signal_gang_need(ctx.world.board(), ctx.net_entry, loaded)) {
            try_small_pad_escape(ctx, goals_cache, pick, ends, esc_loaded, attempt);
        }
    }
    const bool bulk_gang = !loaded.allow_single_bulk_via && ctx.net_entry.bulk && loaded.sense.empty() &&
                           (loaded.amps >= constants::power_redundant_via_amps.value ||
                            loaded.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
    if (!attempt.laid && bulk_gang) {
        through.narrowest = true;
        through.allow_single_bulk_via = true;
        through.need_blockers = false;
        std::vector<std::size_t> goals_now = goals_cache.goals_for(through.amps);
        SearchResult single_slim = seek_signal_path(ctx, through, ends, goals_now, attempt.walled, attempt.fenced);
        if (settle_signal_path(ctx, goals_cache, ends, goals_now, through, single_slim,
                               attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(single_slim);
            attempt.laid = true;
        }
    }
    if (!attempt.laid && !loaded.lanes.empty() && (!ctx.setup.negotiate || !attempt.found.path || !attempt.found.crossed.empty())) {
        const std::vector<Lane> vippo_lanes = vippo_guard_lanes_only(ctx.world.board(), loaded.lanes);
        const auto retry_with_lanes = [&](const std::vector<Lane>& next_lanes) {
            SearchSetup open_loaded = loaded;
            open_loaded.lanes = next_lanes;
            SearchSetup open_through = through;
            open_through.lanes = next_lanes;
            open_through.narrowest = false;
            PickAttemptState open_attempt;
            bool open_fewer = false;
            if (try_primary_and_outer_routes(ctx, goals_cache, pick, ends, open_loaded, open_through, open_attempt) ||
                try_slim_and_tap_routes(ctx, goals_cache, ends, open_loaded, open_through, pick_carried, small_single_tap, open_attempt, open_fewer)) {
                attempt = std::move(open_attempt);
                fewer = open_fewer;
                return true;
            }
            if (attempt.primary_walled || attempt.primary_fenced) {
                attempt = std::move(open_attempt);
                fewer = open_fewer;
            }
            return false;
        };
        const bool tried_vippo = vippo_lanes.size() < loaded.lanes.size() && retry_with_lanes(vippo_lanes);
        if (!tried_vippo && !attempt.laid && !ctx.setup.allow_overlap && (ctx.setup.negotiate || vippo_lanes.empty())) {
            retry_with_lanes({});
        }
    }
    if (!attempt.laid) {
        if (record_failure) record_signal_pick_failure(ctx, pick, loaded, attempt, fewer);
        return false;
    }
    return true;
}

}

std::vector<int> foreign_nets(const World& world, int self_net, const SearchResult& result) {
    std::vector<int> nets;
    if (!result.path) return nets;
    for (const std::size_t id : result.crossed) {
        if (world.present(id) && world.item(id).net != self_net &&
            std::find(nets.begin(), nets.end(), world.item(id).net) == nets.end()) {
            nets.push_back(world.item(id).net);
        }
    }
    return nets;
}

SearchResult seek_signal_path(SignalCtx& ctx, SearchSetup wanted, const std::vector<std::size_t>& ends,
                              const std::vector<std::size_t>& goals_now, bool& walled, bool& fenced) {
    const std::size_t most = wanted.budget;
    bool back = true;
    for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);;
         budget *= static_cast<std::size_t>(constants::probe_growth.value), back = !back) {
        wanted.budget = std::min(budget, most);
        SearchResult result = back ? find_path(ctx.world, wanted, ctx.job.net, ends, goals_now)
                                   : find_path(ctx.world, wanted, ctx.job.net, goals_now, ends);
        ctx.opened += result.opened;
        walled = !result.path && !result.exhausted && back;
        fenced = !result.path && !result.exhausted && !back;
        if (result.path || !result.exhausted || wanted.budget == most) return result;
    }
}

bool try_connect_signal_pick(SignalCtx& ctx, std::size_t pick, const std::vector<std::size_t>& pick_members,
                             const std::vector<std::size_t>& group, const std::vector<std::size_t>& ends,
                             SearchSetup loaded, double nearest, double pick_carried,
                             bool small_single_tap, bool record_failure) {
    loaded.ignore_fixed_blockers = true;
    if (!record_failure) loaded.need_blockers = false;
    const std::size_t budget_cap = ctx.setup.allow_overlap
                                       ? ctx.setup.search.budget
                                       : std::max(ctx.setup.search.budget, static_cast<std::size_t>(signal_budget_cap.value));
    const std::size_t scaled_budget = static_cast<std::size_t>(
        static_cast<double>(loaded.budget) * nearest / constants::budget_span.value);
    const std::size_t budget_lo = std::min(static_cast<std::size_t>(constants::budget_floor.value), budget_cap);
    loaded.budget = std::clamp(scaled_budget, budget_lo, budget_cap);
    const bool both_sides = ctx.fed > 0.0 && ctx.drawn > 0.0;
    double pick_fed = 0.0, pick_drawn = 0.0;
    for (const std::size_t member : pick_members) {
        pick_fed += ctx.fed_of[member];
        pick_drawn += ctx.drawn_of[member];
    }
    const bool pick_needs_feed = both_sides && ctx.balanced && pick_drawn > 0.0 && pick_fed == 0.0;
    const bool pick_needs_draw = both_sides && ctx.balanced && pick_fed > 0.0 && pick_drawn == 0.0;
    std::vector<std::size_t> ortho_added;
    bool already_joined = false;
    double ortho_len = 0.0;
    Nm ortho_width = 0;
    if (try_bridge_orthogonal_stub(ctx, pick, pick_members, loaded, ortho_added, already_joined, ortho_len, ortho_width)) {
        commit_signal_pick(ctx, pick_members, group, ortho_added, ortho_len, 0, ortho_width, true, already_joined);
        return true;
    }
    SignalGoalsCache goals_cache{ctx, pick_needs_feed, pick_needs_draw, {}};
    SearchSetup through = loaded;
    through.soft_from = ctx.fixed;
    PickAttemptState attempt;
    if (!try_signal_fallbacks(ctx, goals_cache, pick, ends, loaded, through, pick_carried, small_single_tap, record_failure, attempt)) {
        return false;
    }
    commit_signal_pick(ctx, pick_members, group, attempt.added, attempt.found.path->length,
                       attempt.found.path->vias, attempt.found.path->least_width, false, false);
    return true;
}

}
