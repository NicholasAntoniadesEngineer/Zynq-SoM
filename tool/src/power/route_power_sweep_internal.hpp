#pragma once

#include "schgen/route_bridge.hpp"
#include "route_bridge_internal.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::route::power_sweep_detail {

using namespace bridge_detail;

struct LaidPower {
    std::vector<PowerPlan> plans;
    std::vector<Item> stitches = {};
    std::vector<PinDrop> extra_drops = {};
    std::string moves;
    std::string splits;
};

struct MovedRail {
    TrackedRail rail;
    std::size_t layer = 0, sweep = 0;
    Nm room = 0;
};

struct DropKey {
    int net = no_net;
    std::string pin;
    std::size_t face = 0;
    std::size_t pad_face = 0;
    Nm from_x = 0, from_y = 0, width = 0, pad_stub_width = 0;
    std::vector<std::pair<Nm, Nm>> vias;
    std::vector<std::pair<Nm, Nm>> path;
    std::vector<Nm> widths;
    std::vector<std::pair<std::pair<Nm, Nm>, std::pair<Nm, Nm>>> pad_stubs;
    bool operator<(const DropKey& other) const;
};

struct PlanMemoKey {
    std::uint64_t seed = 0;
    double press = 0.0;
    double pinch = 0.0;
    bool settle_laid = false;
    std::size_t layer = 0;
    std::vector<int> rails;
    std::map<int, double> shares;
    bool relief = false;
    std::vector<DropKey> beside_drops;
    bool operator<(const PlanMemoKey& other) const;
};

struct SharedPlanMemo {
    std::mutex mutex;
    std::map<PlanMemoKey, PowerPlan> entries;
};

struct Sweep {
    std::vector<PowerVariant> variants;
    std::vector<LaidPower> laid;
    std::vector<std::string> planned;
    std::vector<TrackLaying> tracks;
    std::vector<std::optional<Readiness>> ready;
    std::vector<double> planning, judging;
    std::vector<std::string> faults;
    std::map<int, TrackedRail> off;
    std::map<int, MovedRail> moved;
    std::map<int, std::string> poured;
    std::optional<TrackLaying> bare;
    PowerSeedChoice choice;
};

struct SeedRun {
    PowerVariant variant;
    LaidPower laid;
    std::string planned;
    TrackLaying tracks;
    std::optional<Readiness> ready;
    PowerSeedTrial trial;
    double planning = 0, judging = 0;
    std::string fault;
};

struct SweepContext {
    const std::string& board_text;
    const Board& board;
    const JsonNode& project;
    const RunSetup& setup;
    const std::vector<std::size_t>& layers;
    const std::vector<std::string>& layer_names;
    const std::string& rail_class;
    const PlanRules& rules;
    const CheckReport& bare_check;
    const std::map<int, TrackedRail>& tracked;
    const PourOptions& options;
    std::size_t power_seeds = 0;
    std::size_t threads = 1;
    std::mutex log_mutex;
    std::optional<PreSensed> bare_sensed;
};

void sweep_log(SweepContext& ctx, const std::string& msg);
const PreSensed* get_bare_sensed(SweepContext& ctx);
int find_net_index(const Board& board, const std::string& name);
std::string net_name(const Board& board, int net);

std::optional<Box> pin_bounding_box(const Board& board, int net);
Nm outer_track(const Board& board, int net, double amps);
std::map<int, TrackedRail> heaviest_rail_currents(const Board& board, const std::string& rail_class);
std::optional<std::pair<int, MovedRail>> moved_to_tracks(const Board& board, const std::string& rail_class,
                                                         const std::vector<PowerPlan>& plans, std::size_t sweep,
                                                         const std::set<int>& poured);
std::optional<std::pair<int, MovedRail>> move_sensed_pour_to_tracks(const Board& board, const std::string& rail_class,
                                                                   const std::vector<PowerPlan>& plans, std::size_t sweep,
                                                                   int culprit);
std::optional<std::pair<int, MovedRail>> move_poured_rail_to_tracks(const Board& board, const std::string& rail_class,
                                                                    const std::vector<PowerPlan>& plans, std::size_t sweep,
                                                                    int culprit, const std::string& reason_suffix,
                                                                    bool allow_wider_track);
int find_unreachable_plane_net(const std::string& planned_text, const JsonNode& project, const RunSetup& setup,
                               const std::vector<PowerPlan>& plans, const std::map<int, TrackedRail>& off);
std::map<int, TrackedRail> left_to_tracks(const Board& board, const std::string& rail_class,
                                          const std::vector<std::size_t>& layers);
std::map<int, Box> rail_pins(const Board& board, const std::string& rail_class, const std::map<int, TrackedRail>& tracked);

struct LayContext {
    const Board& board;
    const World& world;
    const PowerSite& site;
    const std::vector<std::size_t>& layers;
    const std::vector<std::string>& layer_names;
    const PowerVariant& variant;
    const PlanRules& rules;
    const std::map<int, Box>& pins;
    SharedPlanMemo& memo;
    bool lock_memo = false;
    bool trial_relief = false;
    std::size_t workers = 1;
};

struct SplitState {
    std::vector<PowerPlan> plans;
    std::map<int, std::vector<std::size_t>> assigned;
    std::map<std::pair<int, std::size_t>, double> rail_shares;
    std::vector<Item> stitches;
    std::vector<PinDrop> extra_drops;
    std::string splits;
    bool stitch_fresh = false;
};

Nm lacking_plans(const std::vector<PowerPlan>& plans);
std::size_t seated_nets(const std::vector<PowerPlan>& current_plans);
PowerPlan memo_plan_power(const LayContext& ctx, std::size_t share_layer, const std::vector<int>& rails,
                          const std::map<int, double>& layer_shares, bool with_relief,
                          const std::vector<const PowerPlan*>& beside_plans);
PowerPlan planned_multi(const LayContext& ctx, const std::map<int, std::vector<std::size_t>>& mapping, std::size_t share,
                        const std::vector<PowerPlan>& beside, bool with_relief,
                        const std::map<std::pair<int, std::size_t>, double>& share_table);
std::map<int, std::vector<std::size_t>> split_layers_of(const std::vector<std::size_t>& layers,
                                                        const std::map<int, std::vector<std::size_t>>& mapping);
void apply_stack_findings(const Board& board, const std::vector<std::size_t>& layers,
                          std::vector<PowerPlan>& target_plans, const std::map<int, std::vector<std::size_t>>& mapping,
                          const std::map<std::pair<int, std::size_t>, double>& share_table,
                          const std::map<int, std::vector<std::size_t>>& splits, const SplitStitch& stitch);
SplitState run_splits(const LayContext& ctx, const std::map<int, std::size_t>& start_given, std::vector<PowerPlan> start_plans);

LaidPower lay_power(const Board& board, const World& world, const PowerSite& site, const std::vector<std::size_t>& layers,
                    const std::vector<std::string>& layer_names, const std::string& rail_class, const PowerVariant& variant,
                    const PlanRules& rules, const std::map<int, TrackedRail>& tracked, std::size_t workers,
                    SharedPlanMemo* shared_memo = nullptr);

void log_route_ready_result(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round_num,
                            const std::string& suffix, const Readiness& report, double dt);
void log_shut_details(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round_num,
                      const std::string& phase, const Readiness& report);
void run_drop_hold_retries(SweepContext& ctx, std::size_t sweep_index, const std::map<int, TrackedRail>& off,
                           const std::string& base_planned, std::size_t ready_workers, SeedRun& run);

std::string drop_summary(const Board& board, const std::vector<PinDrop>& drops);
std::string narrow_rails(const Board& board, const LaidPower& laid);
std::string planned_text(const std::string& board_text, const Board& board, const LaidPower& laid, bool with_drops = true);
std::string unready_text(const Readiness& ready);
void populate_rail_lists(const Board& board, const std::map<int, TrackedRail>& tracked, RailPours& dst,
                         const std::map<int, MovedRail>& moved, const std::map<int, std::string>& poured,
                         const std::map<int, TrackedRail>& off);
RailPours build_bare_failure_result(const SweepContext& ctx, const std::map<int, MovedRail>& moved,
                                    const std::map<int, std::string>& poured, const std::map<int, TrackedRail>& off,
                                    const TrackLaying& bare, double elapsed_seconds);
RailPours build_final_sweep_report(const SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t best_sweep_idx);

}
