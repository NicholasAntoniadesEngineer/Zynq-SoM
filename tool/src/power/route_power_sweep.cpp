#include "route_power_sweep_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace schgen::route {
namespace power_sweep_detail {

void sweep_log(SweepContext& ctx, const std::string& msg) {
    std::ostringstream out_line;
    out_line << msg << "\n";
    std::lock_guard<std::mutex> lock(ctx.log_mutex);
    std::cerr << out_line.str() << std::flush;
}

const PreSensed* get_bare_sensed(SweepContext& ctx) {
    if (!ctx.bare_sensed) ctx.bare_sensed.emplace(build_pre_sensed(ctx.board_text, ctx.project, ctx.setup));
    return &*ctx.bare_sensed;
}

int find_net_index(const Board& board, const std::string& name) {
    for (std::size_t index = 0; index < board.nets.size(); ++index)
        if (board.nets[index].name == name) return static_cast<int>(index);
    return no_net;
}

std::string net_name(const Board& board, int net) {
    return board.nets[static_cast<std::size_t>(net)].name;
}

namespace {

constexpr NamedConstant sweep_stall_missing_floor{"sweep_stall_missing_floor", 5000000, "nm", "policy",
    "minimum remaining missing copper shortfall above which consecutive non-improving sweeps check for infeasibility against remaining overlapping movable donor widths"};
constexpr NamedConstant sweep_stall_rounds{"sweep_stall_rounds", 2, "sweeps", "policy",
    "consecutive non-improving sweeps before stopping when remaining missing copper exceeds both the shortfall floor and remaining overlapping movable donor widths"};
[[maybe_unused]] constexpr std::array route_power_sweep_control_registry{sweep_stall_missing_floor, sweep_stall_rounds};

std::vector<std::size_t> resolve_power_layers(const Board& board, const std::vector<std::string>& layer_names) {
    std::vector<std::size_t> layers;
    for (const std::string& name : layer_names) {
        std::size_t layer = board.rules.layers.size();
        for (std::size_t index = 0; index < board.rules.layers.size(); ++index)
            if (board.rules.layers[index].name == name) layer = index;
        if (layer == board.rules.layers.size()) throw RouteError("route: the board has no copper layer named " + name);
        layers.push_back(layer);
    }
    return layers;
}

void apply_forced_rails(const Board& board, const std::vector<std::size_t>& layers, const std::string& rail_class,
                        const std::map<int, TrackedRail>& tracked, const PourOptions& options,
                        std::map<int, MovedRail>& moved, std::map<int, std::string>& poured) {
    const auto require_net = [&](const std::string& name) -> int {
        const int net = find_net_index(board, name);
        if (net == no_net) throw RouteError("route: the board has no net named " + name);
        return net;
    };
    for (const std::string& name : options.force_poured) poured.emplace(require_net(name), "forced to pour");
    if (options.force_moved.empty()) return;
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    const std::size_t layer = layers.front();
    const bool inner = layer > 0 && layer < board.rules.layers.size() - 1;
    for (const std::string& name : options.force_moved) {
        const int net = require_net(name);
        if (poured.count(net) != 0) throw RouteError("route: net " + name + " cannot be both moved and poured");
        if (tracked.count(net) != 0) continue;
        TrackedRail sized{"forced to outer copper", 0.0, 0, 0};
        if (const auto found = heaviest.find(net); found != heaviest.end()) sized = found->second;
        sized.pour = sized.amps > 0.0 ? width_for(sized.amps, board.rules.layers[layer].copper, inner)
                                      : board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track;
        sized.track = outer_track(board, net, sized.amps);
        moved.emplace(net, MovedRail{sized, layer, 0, sized.pour});
    }
}

std::map<int, TrackedRail> compute_off_rails(const std::map<int, TrackedRail>& tracked,
                                             const std::map<int, MovedRail>& moved,
                                             const std::map<int, std::string>& poured) {
    std::map<int, TrackedRail> next_off;
    for (const auto& [net, rail] : tracked)
        if (poured.count(net) == 0) next_off.emplace(net, rail);
    for (const auto& [net, rail] : moved) next_off.emplace(net, rail.rail);
    return next_off;
}

bool same_off_nets(const std::map<int, TrackedRail>& a, const std::map<int, TrackedRail>& b) {
    if (a.size() != b.size()) return false;
    auto ia = a.begin(), ib = b.begin();
    for (; ia != a.end(); ++ia, ++ib)
        if (ia->first != ib->first) return false;
    return true;
}

std::optional<RailPours> run_initial_bare_checks(SweepContext& ctx, std::map<int, MovedRail>& moved,
                                                 std::map<int, std::string>& poured) {
    const auto bare_started = std::chrono::steady_clock::now();
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off_rails(ctx.tracked, moved, poured);
        std::set<int> leading;
        const TrackLaying bare = off.empty() && ctx.setup.taps.empty()
            ? TrackLaying{}
            : laid_in_order(ctx.board_text, ctx.board, ctx.project, ctx.setup, off, leading, get_bare_sensed(ctx));
        if (bare.refused == no_net) break;
        if ((ctx.tracked.count(bare.refused) != 0 || moved.count(bare.refused) != 0) && poured.count(bare.refused) == 0) {
            moved.erase(bare.refused);
            poured.emplace(bare.refused, "even on the board before any power plan: " + bare.why);
            continue;
        }
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count();
        return build_bare_failure_result(ctx, moved, poured, off, bare, dt);
    }
    if (!ctx.options.bare_check_only) return std::nullopt;
    const std::map<int, TrackedRail> off_now = compute_off_rails(ctx.tracked, moved, poured);
    RailPours out{ctx.board_text, {}, true, 0, 0, ctx.power_seeds, 0, {}, {}};
    out.outcome = "POWER SEEDS: bare pre-check passed (" + std::to_string(off_now.size()) + " off-plane rail(s))";
    out.report = out.outcome + "\n";
    std::ostringstream spent;
    spent << std::fixed << std::setprecision(1)
          << std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count()
          << " s laying before any power plan\n";
    out.timing = spent.str();
    populate_rail_lists(ctx.board, ctx.tracked, out, moved, poured, off_now);
    return out;
}

bool try_reuse_sweep_donor(SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t source_sweep_idx,
                           std::size_t log_sweep_idx, const std::map<int, TrackedRail>& updated_off,
                           const std::map<int, std::string>& poured, std::map<int, MovedRail>& moved, bool log_reuse) {
    if (!same_off_nets(updated_off, sweeps[source_sweep_idx].off)) return true;
    std::set<int> poured_nets;
    for (const auto& entry : poured) poured_nets.insert(entry.first);
    const Sweep& prev = sweeps[source_sweep_idx];
    const std::optional<std::pair<int, MovedRail>> more =
        moved_to_tracks(ctx.board, ctx.rail_class, prev.laid[prev.choice.kept].plans, source_sweep_idx, poured_nets);
    if (log_reuse) {
        std::ostringstream line;
        line << "[pour_rails] sweep " << log_sweep_idx << " reuses sweep " << source_sweep_idx
             << " plan (same off=" << updated_off.size() << "): "
             << (more ? "next donor " + net_name(ctx.board, more->first) : std::string("no further donor"));
        sweep_log(ctx, line.str());
    }
    return more && moved.insert(*more).second;
}

enum class PrecheckStatus { proceed, retry_sweep, stop_loop };

PrecheckStatus run_sweep_bare_precheck(SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t sweep_index,
                                       const std::map<int, TrackedRail>& off, const std::vector<int>& unchecked,
                                       std::set<int>& bare_checked, std::set<int>& bare_solo_ok,
                                       std::map<int, MovedRail>& moved, std::map<int, std::string>& poured) {
    if (sweep_index == 0 || unchecked.empty()) return PrecheckStatus::proceed;
    std::optional<TrackLaying> pre_bare_opt;
    if (off.size() > 1) {
        for (const auto& [net, rail] : off) {
            if (bare_solo_ok.count(net) != 0) continue;
            const auto solo_at = std::chrono::steady_clock::now();
            std::set<int> solo_leading;
            TrackLaying solo = laid_in_order(ctx.board_text, ctx.board, ctx.project, ctx.setup, {{net, rail}}, solo_leading, get_bare_sensed(ctx));
            const double solo_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - solo_at).count();
            if (solo.refused != no_net) {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1) << "[pour_rails] sweep " << sweep_index
                     << " bare solo pre-check: REFUSED " << net_name(ctx.board, solo.refused) << " (" << solo_dt << "s)";
                sweep_log(ctx, line.str());
                pre_bare_opt = std::move(solo);
                break;
            }
            bare_solo_ok.insert(net);
        }
    }
    if (!pre_bare_opt) {
        const auto pre_bare_at = std::chrono::steady_clock::now();
        std::set<int> leading;
        pre_bare_opt = laid_in_order(ctx.board_text, ctx.board, ctx.project, ctx.setup, off, leading, get_bare_sensed(ctx));
        const double pre_bare_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pre_bare_at).count();
        std::ostringstream line;
        line << std::fixed << std::setprecision(1) << "[pour_rails] sweep " << sweep_index << " bare pre-check: "
             << (pre_bare_opt->refused == no_net ? std::string("OK") : "REFUSED " + net_name(ctx.board, pre_bare_opt->refused))
             << " (" << pre_bare_dt << "s)";
        sweep_log(ctx, line.str());
    }
    const TrackLaying& pre_bare = *pre_bare_opt;
    if (pre_bare.refused == no_net) {
        for (const auto& [net, rail] : off) {
            (void)rail;
            bare_checked.insert(net);
            bare_solo_ok.insert(net);
        }
        return PrecheckStatus::proceed;
    }
    int culprit = pre_bare.refused;
    if (unchecked.size() == 1 && moved.count(unchecked.front()) != 0) culprit = unchecked.front();
    if (culprit != no_net && (ctx.tracked.count(culprit) != 0 || moved.count(culprit) != 0) && poured.count(culprit) == 0) {
        moved.erase(culprit);
        const std::string reason = culprit == pre_bare.refused
            ? "even on the board before any power plan: " + pre_bare.why
            : "even on the board before any power plan: conflicts with " + net_name(ctx.board, pre_bare.refused) + " (" + pre_bare.why + ")";
        poured.emplace(culprit, reason);
        const std::map<int, TrackedRail> updated_off = compute_off_rails(ctx.tracked, moved, poured);
        if (!sweeps.empty() && !try_reuse_sweep_donor(ctx, sweeps, sweeps.size() - 1, sweep_index, updated_off, poured, moved, true))
            return PrecheckStatus::stop_loop;
        return PrecheckStatus::retry_sweep;
    }
    return PrecheckStatus::proceed;
}

const PowerSite& ensure_power_site(SweepContext& ctx, const World& world, const std::map<int, TrackedRail>& off,
                                   Nm cell, std::optional<PowerSite>& cached_site, std::set<int>& cached_nets) {
    std::vector<int> nets;
    for (const auto& entry : rail_pins(ctx.board, ctx.rail_class, off)) nets.push_back(entry.first);
    const bool stale = !cached_site || std::any_of(nets.begin(), nets.end(), [&](int net) { return cached_nets.count(net) == 0; });
    if (stale) {
        std::map<std::size_t, std::shared_ptr<const LayerSurvey>> prev_surveys;
        if (cached_site) prev_surveys = std::move(cached_site->surveys);
        for (const int net : nets) cached_nets.insert(net);
        const std::vector<int> all_nets(cached_nets.begin(), cached_nets.end());
        cached_site.emplace(power_site(world, all_nets, cell, ctx.rules, prev_surveys.empty() ? ctx.layers : std::vector<std::size_t>{}));
        if (!prev_surveys.empty()) cached_site->surveys = std::move(prev_surveys);
    }
    return *cached_site;
}

SeedRun plan_seed_run(SweepContext& ctx, const PowerSite& site, const std::map<int, TrackedRail>& off,
                      std::size_t sweep_index, std::size_t inner_workers, SharedPlanMemo& shared_plan_memo,
                      std::uint64_t seed) {
    SeedRun run;
    run.variant = power_variant(seed);
    const World own(ctx.board);
    const auto planned_at = std::chrono::steady_clock::now();
    run.laid = lay_power(ctx.board, own, site, ctx.layers, ctx.layer_names, ctx.rail_class, run.variant, ctx.rules, off, inner_workers, &shared_plan_memo);
    run.planning = std::chrono::duration<double>(std::chrono::steady_clock::now() - planned_at).count();
    run.trial = PowerSeedTrial{seed, true, 0};
    for (const PowerPlan& plan : run.laid.plans) {
        run.trial.ample = run.trial.ample && plan.ample();
        run.trial.missing += missing_copper(plan);
    }
    run.planned = planned_text(ctx.board_text, ctx.board, run.laid);
    run.fault = own_fault(ctx.bare_check, run.planned, ctx.project, ctx.setup);
    if (!run.fault.empty()) run.trial.held = false;
    std::ostringstream line;
    line << std::fixed << std::setprecision(1) << "[pour_rails] sweep " << sweep_index << " seed " << seed
         << ": lay_power done (missing=" << layout::to_mm(run.trial.missing) << " mm, ample="
         << (run.trial.ample ? 1 : 0) << ", " << run.planning << "s)";
    sweep_log(ctx, line.str());
    return run;
}

bool is_unreachable_plane_refusal(const TrackLaying& laying) {
    return laying.refused != no_net && laying.why.find("plane pour unreachable") != std::string::npos;
}

bool check_dead_plane_puddle(SweepContext& ctx, std::size_t sweep_index, const std::map<int, TrackedRail>& off, SeedRun& run) {
    const int dead_net = find_unreachable_plane_net(run.planned, ctx.project, ctx.setup, run.laid.plans, off);
    if (dead_net == no_net) return false;
    run.tracks.refused = dead_net;
    run.tracks.why = "plane pour unreachable by any pin via after rail tracks";
    run.trial.held = false;
    std::ostringstream line;
    line << "[pour_rails] sweep " << sweep_index << " seed " << run.trial.seed
         << ": dead plane puddle " << net_name(ctx.board, dead_net) << " (0 accessible vias)";
    sweep_log(ctx, line.str());
    return true;
}

bool try_move_refused_poured_rail(SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t sweep_index,
                                  const TrackLaying& laying, int culprit, std::map<int, MovedRail>& moved,
                                  const std::map<int, std::string>& poured) {
    if (ctx.tracked.count(culprit) != 0 || moved.count(culprit) != 0 || poured.count(culprit) != 0) return false;
    const Sweep& sweep = sweeps.back();
    const bool dead_puddle = is_unreachable_plane_refusal(laying);
    if (!dead_puddle && laying.sensed.count(culprit) == 0) return false;
    const std::optional<std::pair<int, MovedRail>> moved_rail = dead_puddle
        ? move_poured_rail_to_tracks(ctx.board, ctx.rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1,
                                     culprit, " (moved because its plane pour was unreachable by any pin via)", true)
        : move_sensed_pour_to_tracks(ctx.board, ctx.rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, culprit);
    if (!moved_rail) return false;
    std::ostringstream line;
    line << std::fixed << std::setprecision(3) << "[pour_rails] sweep " << sweep_index
         << (dead_puddle ? ": moved dead-puddle rail " : ": moved poured rail ") << net_name(ctx.board, culprit)
         << (dead_puddle ? " to outer copper" : " to outer copper after planned sense-track refusal")
         << " (pour=" << layout::to_mm(moved_rail->second.rail.pour)
         << " mm, track=" << layout::to_mm(moved_rail->second.rail.track) << " mm)";
    sweep_log(ctx, line.str());
    moved.insert(*moved_rail);
    return true;
}

void judge_seed_run(SweepContext& ctx, std::size_t sweep_index, const std::map<int, TrackedRail>& off,
                    const std::function<std::size_t()>& reserve_ready_workers, SeedRun& run) {
    if (!run.trial.ample || !run.fault.empty()) return;
    if (ctx.options.stop_after_pour) {
        run.trial.held = run.fault.empty();
        return;
    }
    const std::uint64_t seed = run.trial.seed;
    const std::string base_planned = run.planned;
    {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks start";
        sweep_log(ctx, line.str());
    }
    run.tracks = lay_tracks(run.planned, ctx.project, ctx.setup, off);
    run.tracks.tried = true;
    run.trial.held = run.tracks.refused == no_net;
    {
        std::ostringstream line;
        line << std::fixed << std::setprecision(1) << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks "
             << (run.tracks.refused == no_net
                     ? std::string("OK")
                     : "REFUSED " + net_name(ctx.board, run.tracks.refused) +
                           (run.tracks.why.empty() ? std::string() : " [" + run.tracks.why + "]"))
             << " (" << run.tracks.seconds << "s)";
        sweep_log(ctx, line.str());
    }
    if (!run.trial.held) return;
    if (!run.tracks.copper.empty()) run.planned = copper_into(run.planned, ctx.board, run.tracks.copper, planned_family);
    if (!run.tracks.sense.empty()) run.planned = copper_into(run.planned, ctx.board, run.tracks.sense, sensed_family);
    run.fault = own_fault(ctx.bare_check, run.planned, ctx.project, ctx.setup);
    if (!run.fault.empty()) {
        run.trial.held = false;
        return;
    }
    if (check_dead_plane_puddle(ctx, sweep_index, off, run)) return;
    if (ctx.options.skip_route_ready) return;
    const std::size_t ready_workers = std::max<std::size_t>(1, reserve_ready_workers());
    {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round 0 start";
        sweep_log(ctx, line.str());
    }
    const auto judged_at = std::chrono::steady_clock::now();
    RunSetup ready_setup = ctx.setup;
    ready_setup.progress = [&](const std::string& msg) {
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
        std::ostringstream line;
        line << std::fixed << std::setprecision(1) << "[pour_rails] sweep " << sweep_index << " seed " << seed
             << " rr0 +" << dt << "s: " << msg;
        sweep_log(ctx, line.str());
    };
    ReadyOptions ready_options;
    ready_options.threads = ready_workers;
    ready_options.capture_pairs_checkpoint = true;
    run.ready = route_ready(run.planned, ctx.project, ready_setup, ready_options);
    run.judging = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
    run.trial.held = run.ready->ready();
    log_route_ready_result(ctx, sweep_index, seed, 0, "", *run.ready, run.judging);
    run_drop_hold_retries(ctx, sweep_index, off, base_planned, ready_workers, run);
}

Nm remaining_overlapping_donor_width(const SweepContext& ctx, const std::vector<PowerPlan>& plans,
                                     const std::map<int, std::string>& poured) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(ctx.board, ctx.rail_class);
    const std::size_t last = ctx.board.rules.layers.size() - 1;
    Nm total = 0;
    for (const PowerPlan& plan : plans) {
        std::vector<std::pair<int, Box>> tight_boxes;
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor) continue;
            if (const std::optional<Box> tb = pin_bounding_box(ctx.board, rail.net))
                tight_boxes.emplace_back(rail.net, *tb);
        }
        if (tight_boxes.empty()) continue;
        const bool inner = plan.layer > 0 && plan.layer < last;
        const Nm layer_copper = ctx.board.rules.layers[plan.layer].copper;
        for (const RailReport& donor : plan.rails) {
            if (poured.count(donor.net) != 0) continue;
            const auto found = heaviest.find(donor.net);
            if (found == heaviest.end()) continue;
            const Nm pour_w = donor.needed > 0 ? donor.needed : width_for(found->second.amps, layer_copper, inner);
            const Nm track_w = outer_track(ctx.board, donor.net, found->second.amps);
            if (track_w >= pour_w && found->second.amps >= constants::plane_min_amps.value) continue;
            const std::optional<Box> dbox = pin_bounding_box(ctx.board, donor.net);
            if (!dbox) continue;
            const bool overlaps_tight = std::any_of(tight_boxes.begin(), tight_boxes.end(), [&](const auto& tb) {
                return tb.first != donor.net && layout::overlaps(*dbox, tb.second);
            });
            if (overlaps_tight) total += std::max(pour_w, ctx.rules.least);
        }
    }
    return total;
}

bool sweep_stalled_infeasible(SweepContext& ctx, const std::vector<Sweep>& sweeps, const PowerSeedTrial& best,
                              const std::map<int, std::string>& poured) {
    if (best.missing <= static_cast<Nm>(sweep_stall_missing_floor.value)) return false;
    const std::size_t stall_rounds = static_cast<std::size_t>(sweep_stall_rounds.value);
    if (sweeps.size() < stall_rounds + 1) return false;
    const std::size_t prior_end = sweeps.size() - stall_rounds;
    Nm prior_best = std::numeric_limits<Nm>::max();
    for (std::size_t idx = 0; idx < prior_end; ++idx) {
        const Sweep& s = sweeps[idx];
        prior_best = std::min(prior_best, s.choice.tried[s.choice.kept].missing);
    }
    for (std::size_t idx = prior_end; idx < sweeps.size(); ++idx) {
        const Sweep& s = sweeps[idx];
        if (s.choice.tried[s.choice.kept].missing < prior_best) return false;
    }
    const Sweep& cur = sweeps.back();
    const Nm removable = remaining_overlapping_donor_width(ctx, cur.laid[cur.choice.kept].plans, poured);
    if (best.missing <= removable) return false;
    std::ostringstream line;
    line << std::fixed << std::setprecision(2) << "[pour_rails] sweep " << (sweeps.size() - 1)
         << " stopping on infeasible shortfall: missing=" << layout::to_mm(best.missing)
         << " mm > remaining overlapping donor width=" << layout::to_mm(removable)
         << " mm after " << stall_rounds << " non-improving sweeps";
    sweep_log(ctx, line.str());
    return true;
}

bool advance_sweep_state(SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t sweep_index,
                         const std::vector<int>& unchecked, const std::set<int>& bare_checked,
                         std::map<int, MovedRail>& moved, std::map<int, std::string>& poured) {
    const Sweep& sweep = sweeps.back();
    const PowerSeedTrial& best = sweep.choice.tried[sweep.choice.kept];
    if (best.ample && best.held) return false;
    const bool bare_refused = sweep.bare && sweep.bare->refused != no_net;
    const TrackLaying& laying = bare_refused ? *sweep.bare : sweep.tracks[sweep.choice.kept];
    if (laying.refused != no_net) {
        int culprit = laying.refused;
        if (bare_refused && unchecked.size() == 1 && moved.count(unchecked.front()) != 0 && bare_checked.count(laying.refused) != 0)
            culprit = unchecked.front();
        if (!bare_refused && try_move_refused_poured_rail(ctx, sweeps, sweep_index, laying, culprit, moved, poured))
            return true;
        if ((ctx.tracked.count(culprit) == 0 && moved.count(culprit) == 0) || poured.count(culprit) != 0) return false;
        moved.erase(culprit);
        const std::string reason = culprit == laying.refused
            ? laying.why
            : "even on the board before any power plan: conflicts with " + net_name(ctx.board, laying.refused) + " (" + laying.why + ")";
        poured.emplace(culprit, reason);
        const std::map<int, TrackedRail> updated_off = compute_off_rails(ctx.tracked, moved, poured);
        if (sweeps.size() >= 2 && !try_reuse_sweep_donor(ctx, sweeps, sweeps.size() - 2, sweep_index, updated_off, poured, moved, false))
            return false;
        return true;
    }
    if (best.ample) return false;
    if (sweep_stalled_infeasible(ctx, sweeps, best, poured)) return false;
    std::set<int> kept_on;
    for (const auto& entry : poured) kept_on.insert(entry.first);
    const std::optional<std::pair<int, MovedRail>> more =
        moved_to_tracks(ctx.board, ctx.rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, kept_on);
    if (!more) return false;
    moved.insert(*more);
    return true;
}

std::size_t select_best_sweep(const std::vector<Sweep>& sweeps) {
    const Sweep& back = sweeps.back();
    const PowerSeedTrial& back_chosen = back.choice.tried[back.choice.kept];
    if (back_chosen.ample && back_chosen.held) return sweeps.size() - 1;
    const auto sweep_rank = [](const Sweep& s) {
        const PowerSeedTrial& t = s.choice.tried[s.choice.kept];
        const bool fault_free = s.faults[s.choice.kept].empty();
        const bool bare_bad = s.bare && s.bare->refused != no_net;
        const TrackLaying& lay = bare_bad ? *s.bare : s.tracks[s.choice.kept];
        const bool ample_no_refusal = t.ample && lay.refused == no_net;
        const std::size_t findings = s.ready[s.choice.kept] ? s.ready[s.choice.kept]->findings() : std::numeric_limits<std::size_t>::max();
        return std::make_tuple(!fault_free, !ample_no_refusal, !t.ample, t.missing, findings);
    };
    std::size_t best_idx = 0;
    auto best_rank = sweep_rank(sweeps[0]);
    for (std::size_t i = 1; i < sweeps.size(); ++i) {
        const auto rank = sweep_rank(sweeps[i]);
        if (rank < best_rank) {
            best_rank = rank;
            best_idx = i;
        }
    }
    return best_idx;
}

PowerSeedTrial record_seed_trial(SweepContext& ctx, const std::map<int, TrackedRail>& off,
                                 std::uint64_t idx, SeedRun& run, Sweep& sweep) {
    sweep.variants.push_back(run.variant);
    sweep.laid.push_back(std::move(run.laid));
    sweep.planned.push_back(std::move(run.planned));
    sweep.tracks.push_back(std::move(run.tracks));
    sweep.ready.push_back(std::move(run.ready));
    sweep.planning.push_back(run.planning);
    sweep.judging.push_back(run.judging);
    sweep.faults.push_back(run.fault);
    PowerSeedTrial trial = run.trial;
    trial.seed = idx;
    if (sweep.tracks.back().tried && sweep.tracks.back().refused != no_net && !is_unreachable_plane_refusal(sweep.tracks.back())) {
        if (!sweep.bare) {
            std::set<int> leading;
            sweep.bare = laid_in_order(ctx.board_text, ctx.board, ctx.project, ctx.setup, off, leading, get_bare_sensed(ctx));
        }
        trial.last = sweep.bare->refused != no_net;
    }
    return trial;
}

struct SeedPipeline {
    SweepContext& ctx;
    const PowerSite& site;
    const std::map<int, TrackedRail>& off;
    std::size_t sweep_index;
    const std::vector<std::uint64_t>& seed_list;
    std::size_t inner_workers;
    SharedPlanMemo& shared_plan_memo;
    std::vector<SeedRun> runs;
    std::vector<bool> ready;
    std::vector<std::exception_ptr> errors;
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> stop_flag{false};
    std::size_t next_seed = 0;
    std::size_t waiting_idx = 0;
    std::size_t active_planners = 0;
    std::size_t judge_workers = 0;
    std::vector<std::future<void>> workers;

    SeedPipeline(SweepContext& c, const PowerSite& s, const std::map<int, TrackedRail>& o,
                 std::size_t sw, const std::vector<std::uint64_t>& seeds, std::size_t inner,
                 SharedPlanMemo& memo)
        : ctx(c), site(s), off(o), sweep_index(sw), seed_list(seeds), inner_workers(inner),
          shared_plan_memo(memo), runs(seeds.size()), ready(seeds.size(), false), errors(seeds.size()) {}

    ~SeedPipeline() { shutdown(); }

    void start(std::size_t worker_count) {
        workers.reserve(worker_count);
        for (std::size_t w = 0; w < worker_count; ++w)
            workers.push_back(std::async(std::launch::async, [this] { worker_loop(); }));
    }

    void worker_loop() {
        for (;;) {
            std::size_t idx = 0;
            {
                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [&] {
                    if (stop_flag.load(std::memory_order_acquire) || next_seed >= seed_list.size()) return true;
                    const bool judge_waiting_ready = waiting_idx < ready.size() && ready[waiting_idx] && judge_workers == 0;
                    const std::size_t reserved = judge_workers + (judge_waiting_ready ? std::size_t{1} : std::size_t{0});
                    return active_planners * inner_workers + reserved + inner_workers <= ctx.threads;
                });
                if (stop_flag.load(std::memory_order_acquire) || next_seed >= seed_list.size()) break;
                idx = next_seed++;
                ++active_planners;
            }
            SeedRun result;
            std::exception_ptr err;
            try {
                result = plan_seed_run(ctx, site, off, sweep_index, inner_workers, shared_plan_memo, seed_list[idx]);
            } catch (...) {
                err = std::current_exception();
            }
            {
                std::lock_guard<std::mutex> lock(mu);
                if (err) {
                    errors[idx] = err;
                    stop_flag.store(true, std::memory_order_release);
                } else {
                    runs[idx] = std::move(result);
                }
                ready[idx] = true;
                --active_planners;
            }
            cv.notify_all();
        }
    }

    SeedRun& acquire_ready(std::size_t idx) {
        std::unique_lock<std::mutex> lock(mu);
        waiting_idx = idx;
        cv.wait(lock, [&] { return ready[idx] || stop_flag.load(std::memory_order_acquire); });
        if (errors[idx]) std::rethrow_exception(errors[idx]);
        if (!ready[idx]) {
            for (const std::exception_ptr& err : errors)
                if (err) std::rethrow_exception(err);
        }
        judge_workers = 1;
        waiting_idx = idx + 1;
        return runs[idx];
    }

    std::size_t reserve_ready_workers() {
        std::lock_guard<std::mutex> lock(mu);
        const std::size_t used = active_planners * inner_workers;
        const std::size_t budget = ctx.threads > used ? (ctx.threads - used) : std::size_t{1};
        judge_workers = budget;
        return budget;
    }

    void release_judge(bool stop_now) {
        {
            std::lock_guard<std::mutex> lock(mu);
            judge_workers = 0;
            if (stop_now) stop_flag.store(true, std::memory_order_release);
        }
        cv.notify_all();
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mu);
            stop_flag.store(true, std::memory_order_release);
            judge_workers = 0;
        }
        cv.notify_all();
        for (std::future<void>& worker : workers)
            if (worker.valid()) worker.wait();
        workers.clear();
    }
};

void evaluate_sweep_seeds(SweepContext& ctx, const PowerSite& site, const std::map<int, TrackedRail>& off,
                          std::size_t sweep_index, const std::vector<std::uint64_t>& seed_list,
                          SharedPlanMemo& shared_plan_memo, Sweep& sweep) {
    const std::size_t seed_count = seed_list.size();
    const std::size_t stage1_workers = std::min<std::size_t>(ctx.threads, seed_count);
    const std::size_t inner_workers = std::max<std::size_t>(1, ctx.threads / std::max<std::size_t>(1, stage1_workers));
    if (stage1_workers <= 1) {
        const std::size_t ready_workers = std::max<std::size_t>(1, ctx.threads);
        sweep.choice = choose_power_seed(seed_count, [&](std::uint64_t idx) {
            SeedRun run = plan_seed_run(ctx, site, off, sweep_index, inner_workers, shared_plan_memo,
                                        seed_list[static_cast<std::size_t>(idx)]);
            judge_seed_run(ctx, sweep_index, off, [&] { return ready_workers; }, run);
            return record_seed_trial(ctx, off, idx, run, sweep);
        });
        for (std::size_t i = 0; i < sweep.choice.tried.size(); ++i) sweep.choice.tried[i].seed = seed_list[i];
        return;
    }
    SeedPipeline pipeline(ctx, site, off, sweep_index, seed_list, inner_workers, shared_plan_memo);
    pipeline.start(stage1_workers);
    sweep.choice = choose_power_seed(seed_count, [&](std::uint64_t idx) {
        SeedRun& run = pipeline.acquire_ready(static_cast<std::size_t>(idx));
        judge_seed_run(ctx, sweep_index, off, [&] { return pipeline.reserve_ready_workers(); }, run);
        const PowerSeedTrial trial = record_seed_trial(ctx, off, idx, run, sweep);
        pipeline.release_judge((trial.ample && trial.held) || trial.last);
        return trial;
    });
    pipeline.shutdown();
    for (std::size_t i = 0; i < sweep.choice.tried.size(); ++i) sweep.choice.tried[i].seed = seed_list[i];
}

std::vector<std::uint64_t> build_seed_list(const PourOptions& options, std::size_t power_seeds) {
    if (options.single_seed) return {*options.single_seed};
    std::vector<std::uint64_t> seed_list;
    seed_list.reserve(power_seeds);
    for (std::size_t seed = 0; seed < power_seeds; ++seed) seed_list.push_back(static_cast<std::uint64_t>(seed));
    return seed_list;
}

}
}

using namespace power_sweep_detail;

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names,
                     const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads) {
    return pour_rails(board_text, project, layer_names, rail_class, setup, power_seeds, threads, PourOptions{});
}

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names,
                     const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads,
                     const PourOptions& options) {
    if (threads == 0) throw RouteError("route: at least one thread must plan the power seeds");
    if (layer_names.empty()) throw RouteError("route: no power layer is named");
    const PlanRules rules = pour_rules(board_text, setup.pad_vias);
    if (power_seeds == 0) throw RouteError("route: at least one power seed must be planned");
    Board board = board_from_pcb(sexpr_loads(board_text), project);
    state_currents(board, setup.pin_current);
    state_taps(board, setup.taps);
    const World world(board);
    const std::vector<std::size_t> layers = resolve_power_layers(board, layer_names);
    const std::map<int, TrackedRail> tracked = left_to_tracks(board, rail_class, layers);
    const CheckReport bare_check = verify(loaded_board(board_text, project, setup), {});
    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    SweepContext ctx{board_text, board, project, setup, layers, layer_names, rail_class, rules,
                     bare_check, tracked, options, power_seeds, threads, {}, std::nullopt};
    std::map<int, MovedRail> moved;
    std::map<int, std::string> poured;
    apply_forced_rails(board, layers, rail_class, tracked, options, moved, poured);
    if (std::optional<RailPours> early = run_initial_bare_checks(ctx, moved, poured)) return *early;
    std::set<int> bare_checked;
    for (const auto& [net, rail] : compute_off_rails(tracked, moved, poured)) {
        (void)rail;
        bare_checked.insert(net);
    }
    std::set<int> bare_solo_ok = bare_checked;
    SharedPlanMemo shared_plan_memo;
    std::optional<PowerSite> cached_site;
    std::set<int> cached_nets;
    const std::vector<std::uint64_t> seed_list = build_seed_list(options, power_seeds);
    std::vector<Sweep> sweeps;
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off_rails(tracked, moved, poured);
        const std::size_t sweep_index = sweeps.size();
        {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << ": off=" << off.size()
                 << " moved=" << moved.size() << " poured=" << poured.size();
            sweep_log(ctx, line.str());
        }
        std::vector<int> unchecked;
        for (const auto& entry : off)
            if (bare_checked.count(entry.first) == 0) unchecked.push_back(entry.first);
        const PrecheckStatus pre = run_sweep_bare_precheck(ctx, sweeps, sweep_index, off, unchecked, bare_checked, bare_solo_ok, moved, poured);
        if (pre == PrecheckStatus::stop_loop) break;
        if (pre == PrecheckStatus::retry_sweep) continue;
        const PowerSite& site = ensure_power_site(ctx, world, off, cell, cached_site, cached_nets);
        sweeps.emplace_back();
        Sweep& sweep = sweeps.back();
        sweep.off = off;
        sweep.moved = moved;
        sweep.poured = poured;
        evaluate_sweep_seeds(ctx, site, off, sweep_index, seed_list, shared_plan_memo, sweep);
        if (!advance_sweep_state(ctx, sweeps, sweep_index, unchecked, bare_checked, moved, poured)) break;
    }
    return build_final_sweep_report(ctx, sweeps, select_best_sweep(sweeps));
}

}
