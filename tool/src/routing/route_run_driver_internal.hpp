#pragma once

#include "route_run_internal.hpp"
#include "route_run_state_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_guard.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace schgen::route::run_detail {

inline constexpr NamedConstant caged_recovery_max_opens{"caged_recovery_max_opens", 20, "links", "policy",
    "maximum remaining open connection count eligible for the late-round targeted rip-up-first recovery pass"};
inline constexpr NamedConstant caged_recovery_max_blockers{"caged_recovery_max_blockers", 6, "nets", "policy",
    "maximum blocking movable nets lifted together around one caged open net during late-round rip-up-first recovery"};
inline constexpr NamedConstant caged_recovery_rounds{"caged_recovery_rounds", 2, "rounds", "policy",
    "maximum passes of late-round rip-up-first recovery run over remaining caged open nets while open connections strictly decrease"};
inline constexpr NamedConstant senses_alone_retries{"senses_alone_retries", 3, "attempts", "policy",
    "maximum reordering and fallback retries attempted when isolated sense-track routing encounters a cross-net ordering block"};
inline constexpr NamedConstant long_net_budget_span{"long_net_budget_span", 40000000, "nm", "policy",
    "minimum Manhattan span above which a multi-layer non-plane open net scales its search budget during negotiation retries"};
inline constexpr NamedConstant long_net_budget_scale{"long_net_budget_scale", 2.0, "ratio", "policy",
    "multiplier applied to search budget during negotiation retries for long cross-board multi-layer non-plane nets"};
inline constexpr NamedConstant long_net_signal_layers{"long_net_signal_layers", 4, "layers", "policy",
    "minimum routable signal layer count required before a long open net receives negotiation retry budget scaling"};
inline constexpr NamedConstant plane_rip_max_terms{"plane_rip_max_terms", 16, "terminals", "policy",
    "maximum per-plane-net open terminal multiplier applied to rip_chain negotiation attempt cap"};
inline constexpr NamedConstant self_pierce_pre_lean_foreign_cap{"self_pierce_pre_lean_foreign_cap", 2, "tries", "policy",
    "maximum pre-lean self-pierce relocation attempts per terminal when movable foreign pour blockers exist"};
inline constexpr NamedConstant caged_self_pour_cap{"caged_self_pour_cap", 2, "vias", "policy",
    "maximum movable same-net sibling vias lifted per pour-unblock try during late-round caged recovery"};
inline constexpr NamedConstant caged_dir_tries_plain{"caged_dir_tries_plain", 2, "tries", "policy",
    "maximum directional probe tries per caged open net when no saved pour blockers are present"};
inline constexpr NamedConstant caged_dir_tries_pour{"caged_dir_tries_pour", 3, "tries", "policy",
    "maximum directional probe tries per caged open net when saved pour blockers add a dedicated pour-unblock pass"};
inline constexpr NamedConstant caged_sat_probe_cap{"caged_sat_probe_cap", 16, "probes", "policy",
    "maximum PourGuard-rejected probe items collected per open terminal for saturated-pour-pin reinforcement"};
inline constexpr NamedConstant caged_sat_pin_cap{"caged_sat_pin_cap", 4, "pins", "policy",
    "maximum deduplicated saturated pour pins attempted for reinforcement per caged open terminal"};
inline constexpr NamedConstant caged_sat_stitch_cap{"caged_sat_stitch_cap", 3, "vias", "policy",
    "maximum extra stitch vias dropped to reinforce one saturated pour pin during caged recovery"};
inline constexpr NamedConstant caged_sat_pocket_spurn{"caged_sat_pocket_spurn", 2000000, "nm", "policy",
    "radius around a caged open terminal within which its rejected pour probes are spurned when placing saturated-pour stitch vias"};
inline constexpr NamedConstant caged_return_relocate_reach{"caged_return_relocate_reach", 4000000, "nm", "policy",
    "radius around a caged open terminal within which blocking diff-pair return vias are eligible for relocation during caged recovery"};
inline constexpr NamedConstant caged_return_relocate_cap{"caged_return_relocate_cap", 3, "records", "policy",
    "maximum diff-pair return-via records relocated together around one caged open net during late-round caged recovery"};
inline constexpr NamedConstant planned_rail_nudge_max_pins{"planned_rail_nudge_max_pins", 20, "pins", "policy",
    "maximum terminal count of an off-plane planned power rail eligible for width-relaxed nudging during late negotiation rounds while verifying zero lost connections and full ampacity"};
[[maybe_unused]] inline constexpr std::array route_run_local_registry{caged_recovery_max_opens, caged_recovery_max_blockers, caged_recovery_rounds, senses_alone_retries, long_net_budget_span, long_net_budget_scale, long_net_signal_layers, plane_rip_max_terms, self_pierce_pre_lean_foreign_cap, caged_self_pour_cap, caged_dir_tries_plain, caged_dir_tries_pour, caged_sat_probe_cap, caged_sat_pin_cap, caged_sat_stitch_cap, caged_sat_pocket_spurn, caged_return_relocate_reach, caged_return_relocate_cap, planned_rail_nudge_max_pins};

struct Spent {
    double seconds = 0;
    std::size_t opened = 0;
};

struct CoupleMade {
    std::vector<PairResult> spans;
    std::size_t coupled_spans = 0;
    bool all_coupled = false;
};

struct Moved {
    std::size_t when = 0;
    Box box{};
};

struct NegotiationState {
    std::vector<Moved> moved_log;
    std::map<std::size_t, Moved> settled_fail;
    std::size_t clock = 0;
};

struct NetAttemptOutcome {
    bool break_loop = false;
    bool advance = false;
};

struct DriverContext;

struct AttemptCtx {
    DriverContext& ctx;
    NegotiationState& neg;
    const RunSetup& talks;
    std::size_t round = 0;
    std::size_t rip_cap = 0;
    std::size_t requeue_cap = 0;
    bool relax_width = false;
    std::size_t failed = 0;
    std::deque<std::size_t>& queue;
    std::vector<char>& queued;
    std::vector<std::size_t>& requeues;
    std::size_t& pass_ripped;
    std::map<std::pair<std::size_t, std::size_t>, std::size_t>& displaced_by;
    std::optional<Box>& area;
    std::vector<std::size_t> firm;
    std::vector<std::size_t> cycle_firm;
    std::set<std::size_t> given_up;
    std::string tried;
    bool firm_cache_dirty = true;
    Nm cached_width = -1;
    std::vector<std::size_t> cached_base_firm;
    bool world_changed_since_route = true;
    std::size_t rip_chain_limit = 0;
    std::size_t max_total_attempts = 0;
    std::map<std::size_t, std::size_t> term_attempts;
    std::map<std::size_t, std::size_t> term_self_pierce;
    std::optional<std::size_t> prev_plane_pin;
    ClearDeadCache clear_dead{};
};

struct DriverContext {
    World& world;
    const Board& board;
    const RunSetup& stated;
    RunSetup setup;
    RunReport report;
    std::vector<State> states;
    std::vector<std::pair<std::size_t, std::size_t>> couples;
    std::set<int> paired;
    std::vector<char> settled;
    Resumed resumed;
    RouteStage start_stage = RouteStage::start;
    std::size_t fixed = 0;
    std::optional<GlobalPlan> global_holder;
    std::vector<double> tolls;
    CongestionMap congestion;
    std::optional<RouteCheckpoint> loaded_ckpt;
    std::optional<Keeper> keeper_holder;
    std::vector<Lane> all_lanes;
    std::vector<std::optional<std::pair<std::size_t, std::size_t>>> lane_owners;
    std::vector<std::vector<std::size_t>> state_lane_indices;
    std::vector<char> lane_active;
    std::vector<Lane> active_lanes;
    bool lanes_dirty = true;
    std::chrono::steady_clock::time_point stage_start;
    std::chrono::steady_clock::time_point part_start;
    std::size_t part_opened = 0;
    std::size_t stage_joined = 0;
    CheckReport last_judged;
    std::optional<std::pair<std::size_t, std::size_t>> known_faults;
    std::map<std::string, Spent> spent;
    std::map<std::string, std::size_t> lifts;
    std::map<int, std::size_t> index_of;
    std::vector<PairReturnRecord> pair_returns;
    std::size_t lanes_epoch = 0;
    ClearDeadCache clear_dead{};
};

struct DriverSnapshot {
    std::size_t mark = 0;
    std::size_t had = 0;
    std::pair<std::size_t, std::size_t> faults{};
    std::vector<State> states;
    std::vector<Lane> all_lanes;
    std::vector<double> tolls;
    CongestionMap congestion;

    static DriverSnapshot capture(DriverContext& ctx, bool include_lanes);
    void restore(DriverContext& ctx, bool restore_lanes) const;
};

void tell(const DriverContext& ctx, const std::string& line);
void record_part(DriverContext& ctx, const std::string& name);
void record_stage(DriverContext& ctx, const std::string& name, std::size_t joined);
bool whole_state(const World& world, const State& state);
std::vector<std::size_t> with_stubs(const State& state, std::size_t terminal);
std::size_t joined_now(const DriverContext& ctx);
std::size_t links_now(const DriverContext& ctx);
bool check_stopped(DriverContext& ctx);
bool open_state(const State& state);
const std::string& net_name(const DriverContext& ctx, std::size_t index);
void init_active_lanes(DriverContext& ctx, const std::vector<Lane>& source_lanes);
void rebuild_active_lanes(DriverContext& ctx);
void refresh_lanes_for(DriverContext& ctx, std::size_t s_idx);
void route_with_lanes(DriverContext& ctx, const RunSetup& base, State& state, bool senses_only,
                      bool multi_via_only = false, ClearDeadCache* clear_dead = nullptr);
std::string first_hard_fault(const CheckReport& judged);
std::pair<std::size_t, std::size_t> faults_now(DriverContext& ctx);
std::pair<std::size_t, std::size_t> faults_at_start(DriverContext& ctx);
std::string spent_text(DriverContext& ctx, const std::string& net);
RunReport finish_report(DriverContext& ctx, bool mutate_states);
std::optional<RunReport> maybe_stop_after(DriverContext& ctx, RouteStage stage_id);
bool pin_requires_surface_layer(const Board& board, int net, std::size_t pad_layer, double amps);
void sort_unique_ids(std::vector<std::size_t>& ids);
void bound_items(const World& world, const std::vector<std::size_t>& ids, std::optional<Box>& box);
std::vector<std::size_t> build_plane_lean_tree(const World& world, const State& open, std::size_t pin);
void collect_non_plane_probe_targets(const World& world, const State& open_st, std::vector<std::size_t>& joined_tree, std::vector<std::size_t>& unjoined_terms);
bool try_lay_loaded_with_narrowest(World& world, SearchSetup& setup, int net, const std::vector<std::size_t>& comp,
                                    std::vector<std::size_t>& out_added, double& out_len, std::size_t& out_vias, std::size_t& opened);
bool is_movable_own_drop_via(const State& open, std::size_t exclude_pin, Nm open_drill, std::size_t via_id, std::vector<std::size_t>* owners = nullptr);

void init_driver_bootstrap(DriverContext& ctx);
void save_stage_checkpoint(const DriverContext& ctx, RouteStage stage_id);

std::optional<GlobalPlan> build_pair_global(const DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                            const std::vector<std::vector<PairSpan>>& couple_spans);
CoupleMade lay_single_couple_spans(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                   const std::vector<std::vector<PairSpan>>& couple_spans,
                                   const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                   std::size_t couple, std::size_t order_index, bool first_round,
                                   std::vector<char>& solo_failed,
                                   std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed);
std::optional<RunReport> run_pairs_and_global_stage(DriverContext& ctx);
std::optional<RunReport> finalize_pairs_and_rehome(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                                   const std::vector<std::vector<PairSpan>>& couple_spans,
                                                   const std::vector<std::size_t>& best_order, std::vector<CoupleMade>& made);

std::optional<RunReport> run_senses_stage(DriverContext& ctx, std::size_t before_stubs, const std::vector<State>& states_before_stubs);
bool run_first_pass_stage(DriverContext& ctx);

void init_negotiation_talks(DriverContext& ctx, RunSetup& talks);
Nm own_width_of(const Board& board, const State& state, std::size_t pin);
std::vector<std::size_t> firm_by_rule(const DriverContext& ctx, std::size_t mover, Nm width,
                                      const std::vector<std::size_t>& requeues, std::size_t requeue_cap, bool relax_width);
void apply_pin_amps(const DriverContext& ctx, const State& open, SearchSetup& target, std::size_t terminal);
void take_crossing_net(const DriverContext& ctx, std::size_t failed, const std::vector<std::size_t>& in_way,
                       const std::vector<std::size_t>& firm, int net, std::vector<std::size_t>& crossing);
void probe_plane_way(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t pin,
                     std::optional<Path>& way, std::size_t& way_terminal, bool& leaning,
                     std::vector<std::size_t>& in_way, std::vector<std::size_t>& crossing,
                     std::vector<std::size_t>& self_pierce_vias);
void commit_negotiation_way(DriverContext& ctx, const RunSetup& held, State& open, const Path& way,
                            std::size_t way_terminal, bool leaning);
bool run_negotiate_queue(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks, std::size_t round,
                         std::size_t rip_cap, std::size_t requeue_cap, bool use_settled, bool relax_width,
                         std::deque<std::size_t>& queue, std::vector<char>& queued, std::vector<std::size_t>& requeues, std::size_t& pass_ripped);
void route_with_dam_fallback(DriverContext& ctx, const RunSetup& base, State& st);
void retry_open_nets_non_regressive(DriverContext& ctx, const RunSetup& talks);
bool run_overlap_pathfinder_wave(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks);
bool run_negotiation_stage(DriverContext& ctx, RunSetup& talks);

bool run_caged_recovery_stage(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                              const std::function<bool(const State&)>& doomed_fixed_only);
bool run_local_neighborhood_stage(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                  const std::function<bool(const State&)>& doomed_fixed_only);
void collect_caged_probes(const SearchResult& sr, std::vector<Item>& collected_pour_probes);
bool try_saturated_pour_reinforcement(DriverContext& ctx, const RunSetup& talks, std::size_t caged_round, std::size_t failed,
                                      std::optional<std::size_t> target_term, const std::vector<std::size_t>& hard_firm,
                                      std::vector<Item>& collected_pour_probes, std::size_t& round_recovered);

void run_cleanup_passes(DriverContext& ctx, bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults = nullptr);
void run_pre_cleanup_stage(DriverContext& ctx, const RunSetup& talks);
void run_complete_stage(DriverContext& ctx);

}
