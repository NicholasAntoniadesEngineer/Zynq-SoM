#pragma once

#include "schgen/route_search.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant route_passes{"route_passes", 6, "rounds", "policy",
    "rounds over the nets still open; each is looked for through routed copper, every net its way crosses is pulled out, the open net laid, and the pulled nets laid again the same way, those that no longer fit staying open for the next round. The state with the most connections joined is kept. A round that changes nothing ends the search"};
inline constexpr NamedConstant rip_nets{"rip_nets", 3, "nets", "policy",
    "nets moved at once for an open net when no way was found even through routed copper, the nearest of those its search ran into; KiCadRoutingTools reports that small limits beat large ones (docs/rip-up-reroute.md, read 2026-11-27). When a way through routed copper was found, every net it crosses is moved, since the way needs them all gone"};
inline constexpr NamedConstant rip_toll{"rip_toll", 1, "ratio", "policy",
    "added to the factor on the cost of crossing a net's copper each time that net is pulled out to let another through: a search through routed copper then goes round a net that has already given way once rather than through it again, so two nets do not displace each other in turn"};
inline constexpr NamedConstant rip_chain{"rip_chain", 4, "searches", "policy",
    "searches through routed copper one negotiation for an open net may make: each lifts the copper its way crosses, lays the open net along that way and lays the lifted nets again; a lifted net that cannot be laid again is put back and its copper may not be crossed by the next search, so every further search either joins the net or has learned one more piece of copper that cannot move"};
inline constexpr NamedConstant points_per_million{"points_per_million", 1000000, "points", "definition", "lattice points in a million, to print the search volume of a step"};
inline constexpr NamedConstant rip_most{"rip_most", 8, "nets", "policy",
    "most nets one negotiation may move besides its open net; a net whose way would move more is left open in that pass. Each moved net is searched for again, so the work of an exchange grows with this, and KiCadRoutingTools reports that small limits beat large ones (docs/rip-up-reroute.md, read 2026-11-27); on the motor carrier one unlimited exchange round a rail ran for over twenty minutes"};
inline constexpr NamedConstant probe_budget{"probe_budget", 30000, "points", "policy",
    "lattice points the first search for a connection may open, from the end still to be joined; an end shut in a small pocket is found out at the cost of the pocket"};
inline constexpr NamedConstant probe_growth{"probe_growth", 4, "times", "policy",
    "factor by which the budget grows each time a connection is looked for again from its other end, up to the budget the connection is allowed: the searches before the last together open a third of what the last opens, and a search that ends with nothing left to open, from either end, proves there is no way without the rest of the budget being spent"};
inline constexpr NamedConstant dense_pins{"dense_pins", 8, "pads", "policy",
    "pads a part needs before its crowded pins are given exit stubs; smaller parts are reached from any side"};
inline constexpr NamedConstant stub_step{"stub_step", 10000, "nm", "policy",
    "step by which an exit stub is narrowed until it clears its neighbours"};
inline constexpr NamedConstant tidy_rounds{"tidy_rounds", 2, "rounds", "policy",
    "rounds in which every finished net is lifted and routed again by the shortest path with the rest in place, and kept only if it is shorter or has fewer vias"};
inline constexpr NamedConstant tidy_greed{"tidy_greed", 1.2, "ratio", "policy",
    "weight of the remaining-distance estimate when a finished net is routed again alone; nearer one than the first search, so the path found is within a fifth of the shortest"};
inline constexpr NamedConstant pair_rounds{"pair_rounds", 4, "rounds", "policy",
    "times the pairs are laid over, each time with the pairs that failed moved to the front; two pairs that leave one connector between each other's pins only both fit in one order"};
inline constexpr NamedConstant return_reach{"return_reach", 5080000, "nm", "source",
    "farthest a return via may stand, centre to centre, from the via of a pair that changes layer: 200 mil, 'closer is better' (TI SPRAAR7J, text above figure 2-11, read 2026-11-28). The pair's return current changes plane there and needs a path between the two planes"};
inline constexpr NamedConstant half_turn{"half_turn", 0.70710678118654752, "ratio", "geometry", "sine and cosine of 45 degrees, for trying the two diagonals beside a pair's vias when the straight way across is taken"};
inline constexpr NamedConstant merge_tries{"merge_tries", 4, "tries", "policy",
    "times one connection is searched again when the copper it laid joins copper of its net that is too narrow for the current of a pin the joined copper reaches; each try keeps clear of the copper the last one met, or widens a joining track to that current"};
inline constexpr NamedConstant spurn_tries{"spurn_tries", 4, "tries", "policy",
    "searches one connection may cost when a way found drills a pour more than once: the search admits each via against the copper already laid, so a way's own earlier vias are not standing when a later one is judged; laying the way judges each via with the earlier ones in place, and when one is refused the sites whose clearance rings meet it are barred and the connection searched again, or, when no way is left, the way's earlier vias are barred instead. The same bound as merge_tries"};
inline constexpr NamedConstant gang_spurn_tries{"gang_spurn_tries", 6, "tries", "policy",
    "maximum searches one connection may cost in lay_jointly when a path places multiple via gangs and spurning a later gang must flip to spurning earlier drills"};
inline constexpr NamedConstant drop_sites{"drop_sites", 4, "sites", "policy",
    "places for a via a pin's drop to its plane is searched toward, nearest first, after the sites within budget_span of the pin are scanned (the distance at which a connection's scaled budget equals the plain budget, so the drop reaches exactly as far as an ordinary connection of that budget does) and only those where a via may stand are kept (clear of copper and holes, on the pin's own pour, admitted by the pour guard). The same bound as merge_tries and spurn_tries on the searches one connection may cost"};
inline constexpr NamedConstant local_span{"local_span", 4000000, "nm", "policy",
    "span (the two sides of the box round a net's pins, added) up to which a signal net is laid before the plane drops: such a net joins pins a few millimetres apart by one short way, which a drop placed first can close, while a drop may stand anywhere near its pin"};
inline constexpr NamedConstant budget_span{"budget_span", 10000000, "nm", "measured",
    "distance between the two ends of a connection that the base search budget is meant for; a longer connection gets the budget in proportion, since a way round copper already laid opens points along its whole length. Measured on the carrier 2026-12-02 (layout seed 1 of run c2): the first pass joined 1433 of 1526 connections with it against 1412 without, and the connections left open for want of budget fell from 54 to 14"};
inline constexpr NamedConstant budget_floor{"budget_floor", 50000, "points", "measured",
    "least lattice points one connection's search may open, however short the connection; above it the budget grows with the span. Measured 2026-12-02 on the first pass of the carrier and two devkit layouts: of 779 connections made, none opened more in its successful search than the larger of this and the stated budget for every budget_span of its span, and a connection that cannot be made costs its budget each time it is tried"};
inline constexpr NamedConstant progress_stride{"progress_stride", 50, "nets", "policy",
    "nets laid between two lines of the progress log in the first pass: about thirty lines on the carrier's 1500 connections, enough to see where a long run spends its time without a line per net"};
inline constexpr NamedConstant keep_reach{"keep_reach", 3000000, "nm", "policy",
    "distance from copper laid before routing (exit stubs, the vias of pins between a pair's pads, coupled pairs and their return vias) within which a pin not yet searched is searched for its way out before the copper is kept; the length of the lane kept in front of an exit stub, which is long enough for a pin's track to leave its row and reach a via site. A pin already searched keeps the way it was found by, and is searched again only when copper is laid across that way"};
inline constexpr NamedConstant rip_requeues{"rip_requeues", 2, "requeues", "policy",
    "most times a displaced net may be re-queued for multi-hop PathFinder rip-up within one negotiation pass before its items are held firm for the rest of that pass"};
inline constexpr NamedConstant stall_passes{"stall_passes", 2, "rounds", "policy",
    "consecutive negotiation passes that roll back without improving joined connections or reducing faults before negotiation stops"};
inline constexpr NamedConstant endgame_rip_most{"endgame_rip_most", 16, "nets", "policy",
    "most nets one monotonic endgame negotiation may move besides its open net after normal passes finish with connections still open; each attempt rolls back unless total joined connections strictly increases without adding hard faults"};
inline constexpr NamedConstant endgame_passes{"endgame_passes", 2, "rounds", "policy",
    "monotonic endgame polish rounds over remaining open nets using endgame_rip_most, stopping early when all connections join or a round makes no gain"};
inline constexpr NamedConstant endgame_requeues{"endgame_requeues", 4, "requeues", "policy",
    "most times a displaced net may be re-queued within one strictly monotonic endgame transaction before being held firm"};
inline constexpr NamedConstant congestion_bump{"congestion_bump", 1.0, "ratio", "policy",
    "base history increment recorded in the 3D spatial congestion map whenever a track or via is ripped up during negotiation"};
inline constexpr NamedConstant congestion_wall_bump{"congestion_wall_bump", 0.5, "ratio", "policy",
    "history increment recorded in the 3D spatial congestion map on blocking copper when a rip-up exchange fails to land"};
inline constexpr NamedConstant congestion_round_gain{"congestion_round_gain", 0.25, "ratio", "policy",
    "per-round linear multiplier on spatial congestion history increments so later PathFinder rounds escape persistent hotspots"};
inline constexpr NamedConstant congestion_cap{"congestion_cap", 10.0, "ratio", "policy",
    "maximum accumulated spatial congestion value per cell in the 3D history map"};
inline constexpr NamedConstant bound_return_existing{"bound_return_existing", 1500000, "nm", "policy",
    "radius within which an existing reference-plane via already serves as the return path for a single-ended bound signal via before stitching a new return via"};
inline constexpr NamedConstant mask_dam_gap{"mask_dam_gap", 120000, "nm", "policy",
    "minimum copper-to-copper solder mask dam gap kept between an SMD pad edge and its dogbone fanout via in lay_stubs and guard_straddled before falling back to tangent placement"};
inline constexpr NamedConstant acute_heal_passes{"acute_heal_passes", 4, "passes", "policy",
    "maximum passes of collinear track merging and acute-bend healing run per net after dangling-stub pruning"};
inline constexpr NamedConstant acute_cutback_steps{"acute_cutback_steps", 4, "steps", "policy",
    "discrete fractional cutback steps tried when chamfering a free acute bend or converting an anchored acute spearhead into an orthogonal T-junction"};
inline constexpr NamedConstant pair_stub_yield_cap{"pair_stub_yield_cap", 4, "stubs", "policy",
    "maximum non-pair exit stubs temporarily lifted when retrying a differential pair that failed to couple or bounced between layers over a short hop"};
inline constexpr NamedConstant pair_short_hop_limit{"pair_short_hop_limit", 5000000, "nm", "policy",
    "minimum intermediate leg length below which a multi-via differential pair on a shared signal layer retries by yielding nearby non-pair exit stubs"};
inline constexpr NamedConstant via_direct_snap_limit{"via_direct_snap_limit", 150000, "nm", "policy",
    "maximum endpoint-to-via-center offset allowed to close with a direct chord when no collinear or octilinear dogleg fits"};
inline constexpr NamedConstant power_redundant_via_amps{"power_redundant_via_amps", 0.5, "A", "policy",
    "minimum pin current on a plane net above which plane-drop routing attempts at least two parallel vias when space permits"};
inline constexpr NamedConstant cleanup_passes{"cleanup_passes", 3, "passes", "policy",
    "maximum convergence passes of via-center snapping, dangling pruning, butt-joint closure, T-junction splitting, and acute-bend healing"};
inline constexpr NamedConstant min_split_gap{"min_split_gap", 50000, "nm", "policy",
    "minimum separation from an existing track endpoint or prior split vertex before split_t_junctions creates an interior split"};
inline constexpr NamedConstant micro_seg_collapse{"micro_seg_collapse", 50000, "nm", "policy",
    "maximum segment length eligible for redundant-cycle removal or vertex contraction in heal_acute_bends"};
inline constexpr NamedConstant lean_detour_trigger{"lean_detour_trigger", 2500000, "nm", "policy",
    "surface plane-drop detour length above which an off-plane single-via terminal probes leaning onto an already-dropped same-net terminal"};
inline constexpr NamedConstant lean_saving_floor{"lean_saving_floor", 500000, "nm", "policy",
    "minimum copper length reduction required before an off-plane terminal replaces a long surface plane drop with a lean onto a nearby same-net terminal"};
inline constexpr NamedConstant bridge_arch_max{"bridge_arch_max", 3000000, "nm", "policy",
    "maximum back-side standoff height tried for an analytic octilinear U-arch bridging redundant differential-pair pads on a shared signal layer"};
inline constexpr NamedConstant bridge_exit_clear{"bridge_exit_clear", 1000000, "nm", "policy",
    "partner-facing exit corridor depth kept clear in front of the chosen differential-pair exit pads during redundant-pad bridging"};
inline constexpr NamedConstant power_cap_bridge_reach{"power_cap_bridge_reach", 4000000, "nm", "policy",
    "maximum centre-to-centre distance from a high-current power plane pad to a same-face two-pad shunt passive eligible for local surface bridging"};
inline constexpr NamedConstant power_busbar_pitch_margin{"power_busbar_pitch_margin", 10000, "nm", "policy",
    "extra centre-to-centre clearance margin added when probing an adjacent octilinear companion via for a compact two-via power busbar drop"};
inline constexpr NamedConstant pair_return_existing{"pair_return_existing", 1200000, "nm", "policy",
    "radius within which an existing reference-plane via or through-hole pad already stitches a differential-pair layer transition before adding new return vias"};
inline constexpr NamedConstant bulk_rail_min_track{"bulk_rail_min_track", 800000, "nm", "policy",
    "minimum track width enforced on primary trunks and plane-drop feeders of bulk power inlet rails"};
inline constexpr NamedConstant bulk_rail_min_vias{"bulk_rail_min_vias", 2, "vias", "policy",
    "minimum parallel via count preferred for layer changes and plane drops on bulk power inlet rails"};
inline constexpr NamedConstant sw_trunk_min_track{"sw_trunk_min_track", 1000000, "nm", "policy",
    "preferred minimum trunk track width between the switching-node power pins of a layer-restricted switch net, capped by the narrower pin pad span"};
inline constexpr NamedConstant cycle_prune_limit{"cycle_prune_limit", 2000000, "nm", "policy",
    "maximum mutable edge length eligible for redundant-cycle deletion in heal_acute_bends when removing an acute bend"};
inline constexpr NamedConstant signal_return_existing{"signal_return_existing", 2000000, "nm", "policy",
    "radius within which an existing reference-plane via or through-hole pad spanning the same reference planes already serves as the return path for a general signal via that changes reference plane before stitching a new return via"};
inline constexpr NamedConstant signal_return_reach{"signal_return_reach", 2000000, "nm", "policy",
    "farthest ring searched, centre to centre, for a best-effort return via beside a general signal via that changes reference plane between two layers of the same reference net"};
inline constexpr NamedConstant power_cap_cluster_span{"power_cap_cluster_span", 7000000, "nm", "policy",
    "farthest centre-to-centre distance from the seed power pad that a daisy-chained same-face shunt passive may stand and still join the seed's local surface power cluster"};
inline constexpr NamedConstant min_stub_floor{"min_stub_floor", 100000, "nm", "policy",
    "least width an exit stub, guard stub or escape neck is narrowed to when clearing its neighbours, unless the net's own track is narrower or the board's least track is wider"};
inline constexpr NamedConstant pair_alt_tip_cap{"pair_alt_tip_cap", 2, "tips", "policy",
    "maximum alternate redundant-pad tip combinations tried per differential-pair span after the primary tip combination fails to couple"};
inline constexpr NamedConstant pair_comb_tip_cap{"pair_comb_tip_cap", 2, "tips", "policy",
    "maximum tip combinations tried during a combined stub-yield retry for an uncoupled differential-pair span"};
inline constexpr NamedConstant pair_retry_budget_div{"pair_retry_budget_div", 4, "ratio", "policy",
    "divisor applied to search_budget for speculative differential-pair alternate-tip, via-avoidance, and combined-yield retries so hard pairs on large boards do not multiply full spine searches"};
inline constexpr NamedConstant deg1_stub_snap_limit{"deg1_stub_snap_limit", 50000, "nm", "policy",
    "maximum separation between two same-net same-layer degree-one track endpoints within which cleanup snaps the grid track endpoint directly onto the stub tip: one half of the default lattice pitch, covering both the sub-grid exit-stub mismatch of off-grid pads and the 35 um mismatch of 0.4 mm pitch connector exit stubs against the 0.1 mm routing grid"};
inline constexpr NamedConstant sub_micron_seg_limit{"sub_micron_seg_limit", 1000, "nm", "policy",
    "maximum track segment length below which global cleanup contracts the degenerate sub-micron segment across all nets"};
inline constexpr NamedConstant sub_micron_acute_cos{"sub_micron_acute_cos", 0.02617694830787315, "ratio", "geometry",
    "cosine of eighty-eight point five degrees matching the one-point-five-degree discrete-grid acute-angle tolerance when contracting sub-micron degenerate segments"};
inline constexpr NamedConstant large_pad_vip_span{"large_pad_vip_span", 2000000, "nm", "policy",
    "minimum pad span required on both axes before via-in-pad placement enforces large_pad_vip_inset from the pad boundary"};
inline constexpr NamedConstant large_pad_vip_inset{"large_pad_vip_inset", 150000, "nm", "policy",
    "preferred minimum copper-to-pad-edge inset required when dropping a via-in-pad inside a large pad spanning at least large_pad_vip_span on both axes before falling back to vip_edge_inset"};
inline constexpr NamedConstant large_pad_vip_detour_cap{"large_pad_vip_detour_cap", 2500000, "nm", "policy",
    "maximum off-pad feeder track length accepted during the large_pad_vip_inset plane-drop tier before falling back to vip_edge_inset inside the large pad"};
inline constexpr NamedConstant escape_leg_budget{"escape_leg_budget", 120000, "points", "policy",
    "maximum search points per leg during small-pad multi-via escape"};
inline constexpr NamedConstant escape_max_total_hubs{"escape_max_total_hubs", 12, "count", "policy",
    "maximum total candidate gang hubs tried across all target layers per pin during small-pad escape"};
inline constexpr NamedConstant escape_max_pour_probes{"escape_max_pour_probes", 24, "probes", "policy",
    "Maximum rejected PourGuard gang probes per escape ring"};
inline constexpr NamedConstant amps_cache_scale{"amps_cache_scale", 1000.0, "ratio", "definition",
    "milliamp scaling factor for memoizing ampacity-capable goal sets"};
inline constexpr NamedConstant tht_thermal_moat{"tht_thermal_moat", 500000, "nm", "policy",
    "thermal relief clearance moat radius around same-net through-hole pads avoided by standalone return vias"};
inline constexpr NamedConstant self_pierce_term_cap{"self_pierce_term_cap", 6, "tries", "policy",
    "maximum same-net sibling piercing via relocation attempts per terminal"};
inline constexpr NamedConstant cycle_congestion_gain{"cycle_congestion_gain", 2.0, "ratio", "policy",
    "multiplier applied to history congestion bumps when breaking a reciprocal two-net displacement cycle in negotiation"};
inline constexpr NamedConstant plane_lean_local_reach{"plane_lean_local_reach", 15000000, "nm", "policy",
    "local radius around an open plane terminal when pruning large plane-net leaning goal trees"};
inline constexpr NamedConstant plane_lean_max_targets{"plane_lean_max_targets", 64, "items", "policy",
    "maximum goal copper items kept in a plane-net leaning search tree to keep search span and heuristic local"};
inline constexpr NamedConstant plane_lean_min_targets{"plane_lean_min_targets", 16, "items", "policy",
    "minimum nearest goal copper items retained in a plane-net leaning search tree even when farther than local reach"};
inline constexpr NamedConstant rail_negotiate_toll{"rail_negotiate_toll", 10.0, "toll", "policy",
    "initial rip-up toll assigned to pre-planned off-plane power rails promoted to negotiable copper so signals route around them unless genuinely trapped"};
inline constexpr std::array route_run_registry{route_passes, rip_nets, probe_budget, probe_growth, dense_pins, stub_step, tidy_rounds, tidy_greed, pair_rounds, rip_toll, rip_chain, rip_most, return_reach, half_turn, merge_tries, spurn_tries, gang_spurn_tries, drop_sites, local_span, progress_stride, budget_span, budget_floor, keep_reach, points_per_million, rip_requeues, stall_passes, endgame_rip_most, endgame_passes, endgame_requeues, congestion_bump, congestion_wall_bump, congestion_round_gain, congestion_cap, bound_return_existing, mask_dam_gap, acute_heal_passes, acute_cutback_steps, pair_stub_yield_cap, pair_short_hop_limit, via_direct_snap_limit, power_redundant_via_amps, cleanup_passes, min_split_gap, micro_seg_collapse, lean_detour_trigger, lean_saving_floor, bridge_arch_max, bridge_exit_clear, power_cap_bridge_reach, power_busbar_pitch_margin, pair_return_existing, bulk_rail_min_track, bulk_rail_min_vias, sw_trunk_min_track, cycle_prune_limit, signal_return_existing, signal_return_reach, power_cap_cluster_span, min_stub_floor, pair_alt_tip_cap, pair_comb_tip_cap, pair_retry_budget_div, deg1_stub_snap_limit, sub_micron_seg_limit, sub_micron_acute_cos, large_pad_vip_span, large_pad_vip_inset, large_pad_vip_detour_cap, escape_leg_budget, escape_max_total_hubs, escape_max_pour_probes, amps_cache_scale, tht_thermal_moat, self_pierce_term_cap, cycle_congestion_gain, plane_lean_local_reach, plane_lean_max_targets, plane_lean_min_targets, rail_negotiate_toll};
}

enum class RouteStage : std::uint8_t {
    start,
    stubs,
    pairs,
    senses,
    first_pass,
    negotiate,
    pre_cleanup,
    complete
};

std::optional<RouteStage> parse_route_stage(const std::string& text);
std::string route_stage_name(RouteStage stage);

struct BusMatchRule {
    std::string name;
    Nm tolerance = 0;
    std::vector<std::vector<std::string>> members;
    bool operator==(const BusMatchRule& other) const {
        return name == other.name && tolerance == other.tolerance && members == other.members;
    }
};

struct RunSetup {
    SearchSetup search;
    std::size_t passes = static_cast<std::size_t>(constants::route_passes.value);
    std::size_t orders = 1, order = 0;
    bool pairs_only = false, senses_alone = false, defer_senses = false, drops_alone = false, stop_orders = true, pad_vias = true, negotiate = false, resume = false, negotiable_rails = false, tidy = true, tidy_resumed = false, fail_fast_only = false;
    std::map<std::string, std::vector<std::string>> class_layers = {};
    std::map<std::string, std::vector<std::string>> net_layers = {};
    std::map<std::string, Nm> net_min_track = {};
    std::set<std::string> bulk_rails = {};
    std::map<std::string, double> pin_current = {};
    std::map<std::string, Nm> pair_skew = {};
    std::vector<std::pair<std::string, std::string>> pairs = {};
    std::vector<BusMatchRule> bus_match = {};
    std::vector<std::string> bound = {};
    std::map<std::string, std::string> taps = {};
    std::vector<std::string> references = {};
    const std::atomic<std::size_t>* lowest_clean = nullptr;
    std::set<std::string> only = {};
    std::function<void(const std::string&)> progress = {};
    RouteStage stop_after = RouteStage::complete;
    std::string checkpoint_in = {};
    std::string checkpoint_out = {};
    bool cleanup_only = false;
    bool reopen_negotiate = false;
    bool allow_overlap = false;
};

struct NetOutcome {
    int net = no_net;
    std::size_t links = 0, joined = 0, vias = 0;
    double length = 0;
    Nm least_width = 0;
    std::string failure;
    bool spent = false;
};

struct TerminalState {
    int net = no_net;
    std::size_t pad = 0;
    bool done = false;
    std::vector<std::size_t> stub = {};
    std::vector<Item> copper = {};
};

struct RunStage {
    std::string name;
    double seconds = 0;
    std::size_t joined = 0, gained = 0;
};

struct RunPart {
    std::string name;
    double seconds = 0;
    std::size_t opened = 0;
};

struct RunReport {
    std::vector<NetOutcome> nets;
    std::size_t links = 0, joined = 0, vias = 0, passes = 0, opened = 0, ripped = 0, first_joined = 0, stubs = 0, inward = 0, drilled_stubs = 0, tidied = 0;
    double tidy_saved = 0;
    std::size_t pairs = 0, coupled_pairs = 0, pair_rounds = 1, guarded = 0, returns = 0, bound_returns = 0, signal_returns = 0, unmatched_pairs = 0, held = 0, kept_opened = 0;
    std::size_t kelvin_pairs = 0, kelvin_coupled = 0;
    std::vector<std::string> bare_changes;
    double coupled_length = 0, breakout_length = 0;
    std::vector<std::string> loose_pairs;
    std::string global;
    std::vector<std::string> shut_pins;
    std::vector<std::string> held_pins;
    std::size_t resumed = 0, resumed_nets = 0, kept_pairs = 0;
    std::vector<std::string> lifted;
    std::vector<RunStage> stages;
    std::vector<RunPart> parts;
    std::vector<std::pair<double, std::string>> pair_skews;
    std::size_t bus_groups = 0, matched_bus_groups = 0, meander_waves = 0;
    double meander_length = 0;
    std::vector<std::pair<double, std::string>> bus_skews;
    double length = 0;
    std::vector<std::size_t> pass_failures;
    std::vector<std::size_t> sensed;
    std::vector<TerminalState> terminals;
    std::vector<int> coupled_nets;
    std::vector<Lane> lanes;
    double global_overuse = 0;
    bool stopped = false;
    std::vector<std::string> crowded_cells;
    bool complete() const { return links == joined; }
    std::string summary(const Board& board) const;
    std::string timing() const;
};

struct ShutExit {
    std::string pin, blocker;
};

struct PairNets {
    int first = no_net, second = no_net;
};

struct CrowdedPin {
    std::size_t pad = 0;
    std::string part;
    bool along_x = false;
    Nm sign = 1, line = 0;
    std::size_t rank = 0;
};

struct JoinJob {
    int net = no_net;
    bool plane = false;
    std::vector<std::vector<std::size_t>> terminals;
    std::vector<std::size_t> planted;
};

std::vector<ShutExit> shut_exits(const World& world);
std::vector<PairNets> differential_pairs(const World& world);
std::vector<CrowdedPin> crowded_pins(const World& world);
std::vector<JoinJob> join_jobs(const World& world);
RunReport route_all(World& world, const RunSetup& setup);
void verify_faults(bool verify);
std::vector<std::vector<std::size_t>> chains_of(const World& world, const std::vector<std::size_t>& group, const std::vector<std::size_t>& pads);
bool reaches_own_plane(const World& world, int net, const std::vector<std::size_t>& from);

}
