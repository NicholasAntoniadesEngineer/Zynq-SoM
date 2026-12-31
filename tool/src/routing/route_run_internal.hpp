#pragma once

#include "schgen/route_run.hpp"
#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_search.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace schgen::route::run_detail {

inline constexpr NamedConstant vip_min_inset{"vip_min_inset", 50000, "nm", "policy",
    "minimum copper-to-pad-edge inset required whenever a via center lies inside a same-net SMD pad"};
inline constexpr std::array route_run_internal_registry{vip_min_inset};

struct Terminal {
    std::vector<std::size_t> items;
    Point centre;
};

struct Job {
    int net = no_net;
    bool plane = false;
    std::vector<Terminal> terminals;
    std::vector<std::size_t> planted;
    double span = 0;
    std::size_t failures = 0;
};

struct PairSpan {
    std::size_t near_first = 0, near_second = 0, far_first = 0, far_second = 0;
    double span = 0;
};

struct PairBridge {
    std::map<std::size_t, std::vector<std::size_t>> first_groups;
    std::map<std::size_t, std::vector<std::size_t>> second_groups;
    std::map<std::size_t, std::vector<std::size_t>> first_copper;
    std::map<std::size_t, std::vector<std::size_t>> second_copper;
    std::map<std::size_t, Point> first_exit_tip;
    std::map<std::size_t, Point> second_exit_tip;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::pair<Point, Point>>> alt_tips;
    std::size_t first_links = 0, second_links = 0;
    double first_length = 0, second_length = 0;
    std::size_t first_vias = 0, second_vias = 0;
};

struct NetBalance {
    double fed = 0.0;
    double drawn = 0.0;
    double max_feed = 0.0;
    double whole = 0.0;
    bool balanced = true;
    double load_floor = 0.0;
};

struct Load {
    bool sound = true, narrow_new = false, narrow_old = false;
    double amps = 0;
    std::vector<std::size_t> touched;
    std::vector<std::size_t> narrow_old_items;
};

struct Refusal {
    std::optional<Point> site;
    std::vector<Point> earlier;
};

struct State {
    Job job;
    std::vector<std::size_t> items;
    std::vector<char> done;
    NetOutcome outcome;
    std::vector<int> walls;
    std::size_t crossing = 0;
    std::optional<Path> through;
    std::size_t through_terminal = 0;
    std::vector<std::vector<std::size_t>> stubs;
    bool coupled = false;
    std::string tried;
    std::vector<std::vector<std::size_t>> drops;
    std::vector<char> leans;
    std::vector<std::size_t> wall_items;
    struct Laid {
        std::vector<std::size_t> items;
        double length = 0;
        std::size_t vias = 0;
        bool coupled = false;
        std::vector<std::size_t> trunk_items = {};
    };
    std::vector<Laid> paths;
    std::vector<double> amps;
    std::vector<std::vector<std::size_t>> taps;
    std::vector<std::vector<std::size_t>> sensed;
    std::vector<char> held;
    bool resumed = false;
    bool planned_rail = false;
    bool kelvin_coupled = false;
    double sensed_length = 0;
    std::size_t sensed_vias = 0;
};

struct PlaneClusterStatus {
    double signed_amps = 0.0;
    double magnitude = 0.0;
    std::size_t stated_count = 0;
    bool planted = false;
    std::size_t plane_vias = 0;
    Nm min_drill = 0;
    double carried() const {
        return std::abs(signed_amps) <= magnitude * static_cast<double>(stated_count) * std::numeric_limits<double>::epsilon()
                   ? 0.0
                   : std::abs(signed_amps);
    }
    std::size_t needed() const { return carried() > 0.0 ? vias_for(carried(), min_drill) : std::size_t{0}; }
};

struct Keep {
    std::size_t state = 0, terminal = 0;
    std::vector<std::size_t> goals;
    std::string sense;
    Box box;
    bool probed = false;
    std::vector<Item> witness;
    Box reach;
    std::size_t exhausted_probes = 0;
};

class Keeper {
public:
    Keeper(const World& world, const std::vector<State>& states, const SearchSetup& setup);

    std::vector<std::size_t> lay(World& world, const std::function<std::vector<std::size_t>()>& laying);
    void invalidate(std::size_t state, std::size_t terminal);

    const std::vector<Keep>& keeps() const { return keeps_; }
    std::vector<Keep>& mutable_keeps() { return keeps_; }

    std::size_t opened = 0, held = 0;
    std::vector<std::string> notes;

private:
    bool live(const Keep& keep) const;
    static std::vector<Item> near_of(const Keep& keep, const std::vector<Item>& path);
    SearchResult way_of(const World& world, const Keep& keep, bool wide = false);
    std::vector<std::size_t> shut_by(const World& world, const std::vector<std::size_t>& added);

    const std::vector<State>& states_;
    SearchSetup search_;
    std::vector<Keep> keeps_;
};

struct Stubs {
    std::size_t laid = 0, inward = 0, drilled = 0;
};

struct Resumed {
    std::vector<std::size_t> kept;
    std::vector<std::string> lifted;
};

struct NetAudit {
    const World& world;
    const Board& board;
    State& state;
    int net = no_net;
    std::size_t fixed_count = 0;
    std::size_t term_count = 0;
    Nm via_drill = 0;
    const NetClass& entry;
    std::set<std::size_t> coupled_ids;
    std::vector<std::size_t> owned;
    std::vector<char> was_plane_done, was_holes_ok, was_cluster_holes_ok, was_load_sound, tap_connected;
    std::vector<std::size_t> comp_before;
    std::vector<std::string> tap_owner;
    std::vector<std::size_t> active_taps;
    std::unordered_map<std::size_t, std::vector<std::size_t>> item_terms;
    std::size_t total_stated = 0;
    bool has_load = false;
    bool was_pour_ok = false;
    std::vector<std::size_t> plane_layers;
    std::vector<std::size_t> base_drilled_ids;
    std::vector<Islands> base_islands;
    bool has_split_plane = false;
    std::size_t plane_comp_before = 0;
    mutable std::vector<std::size_t> cached_drilled_ids;
    mutable std::vector<Islands> cached_islands;
    mutable std::size_t cached_hole_changes = 0;

    static bool compatible(const Item& self, const Item& other) {
        if (other.kind == ItemKind::pad) return true;
        if (self.sense) return other.sense && other.owner == self.owner;
        return !other.sense;
    }

    NetAudit(const World& w, State& s);
    std::vector<std::size_t> compute_components() const;
    std::size_t compute_plane_components(const std::vector<Islands>& layer_islands) const;
    bool plane_components_sound() const;
    void inherit_terms(std::size_t old_id, const std::vector<std::size_t>& new_ids);
    bool plane_terminal_sound(std::size_t t) const;
    bool net_sound_for(const std::vector<std::size_t>& affected_ids) const;
    bool net_sound() const;
    void finish(const std::map<std::size_t, std::vector<std::size_t>>& replaced, const std::set<std::size_t>& gone, const std::vector<std::size_t>& extra_items);
};

bool verifying_faults();
Point centre_of(const Item& item);
bool on_own_plane(const Board& board, const Item& item);
std::vector<Job> jobs_of(const World& world);
bool laid_before(const Board& board, const Job& a, const Job& b);
std::vector<std::pair<std::size_t, std::size_t>> couples_of(const Board& board, const std::vector<const Job*>& jobs);
std::vector<PairSpan> pair_spans(const Board& board, const Job& one, const Job& two, const PairBridge* bridge = nullptr);
std::size_t pads_named(const Board& board, const Item& pad);
NetBalance balance_of(const Board& board, const Job& job, std::vector<double>* fed_of = nullptr,
                      std::vector<double>* drawn_of = nullptr, std::vector<double>* carried = nullptr);
Load load_of(const World& world, const std::vector<std::size_t>& added, BranchCluster cluster = BranchCluster::growing, double floor_amps = 0.0);
bool drilled(const Item& item);
bool has_same_via(const World& world, const Item& drilled);
bool via_vip_inset_ok(const World& world, const Item& drilled, Nm min_inset = static_cast<Nm>(vip_min_inset.value));
bool commit(World& world, const Path& path, std::vector<std::size_t>& added, Refusal& refusal,
            const SearchSetup* overlap_guard = nullptr);
void note_walls(const World& world, const std::vector<std::size_t>& blockers, std::size_t fixed, int self, Point about, std::map<int, double>& nearest, std::vector<std::size_t>& seen);
bool lay_jointly(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find, SearchResult& found, bool searched, std::vector<std::size_t>& added,
                 const std::function<bool(const SearchResult&)>& usable, bool sound, Load* failed_load = nullptr, double floor_amps = 0.0, std::size_t max_spurns = 0,
                 const SearchSetup* overlap_guard = nullptr);
bool lay_admitted(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find, SearchResult& found, std::vector<std::size_t>& added);
std::string spurned_note(bool spurned);
bool lay_loaded(World& world, SearchSetup setup, int net, const std::vector<std::size_t>& sources, std::vector<std::size_t> goals, bool drop, bool merge,
                std::vector<std::size_t>& added, SearchResult& found, std::size_t& opened, Load* failed_load = nullptr);
bool laid_sound(World& world, std::size_t mark, const std::vector<std::size_t>& added);
std::vector<std::size_t> copper_from(const World& world, int net, std::vector<std::size_t> queue);
std::size_t total_stated_pads_on_net(const Board& board, int net);
bool planted_in_plane(const Board& board, const Item& pad);
PlaneClusterStatus plane_cluster_status(const World& world, int net, const std::vector<std::size_t>& seeds);
bool plane_cluster_sound(const World& world, int net, const std::vector<std::size_t>& seeds, std::size_t total_stated_on_net);
std::vector<std::size_t> standalone_plane_vias(const World& world, int net, const std::unordered_set<std::size_t>& skip);
void trim_local_lean_tree(const World& world, Point origin, std::vector<std::size_t>& tree);
Box bound_of(const std::vector<Item>& items);
bool try_compact_busbar_around(World& world, int net, const SearchSetup& drop, double amps, Point focus_pt,
                               const std::vector<std::size_t>& cluster_ids, std::size_t preferred_layer,
                               Nm radius_mult, std::vector<std::size_t>& out_added, double& out_len,
                               std::vector<Point>& spurned);
Nm stub_floor_width(const Board& board, const NetClass& entry);
Nm stub_floor_of(const Board& board, int net);
bool track_crosses_split(const Board& board, const Item& item);
bool sense_reaches_tap(const World& world, int net, const std::vector<std::size_t>& pin_items, const std::vector<std::size_t>& tap_items, const std::string& owner);
__int128 cross128(Point a, Point b, Point c);
__int128 dot128(Point a, Point b, Point c, Point d);
double segment_distance(Point p, Point a, Point b);
bool is_octilinear(Point a, Point b);
std::vector<std::vector<Point>> octilinear_paths(Point from, Point to);
std::optional<Point> project_strict_inside(Point a, Point b, Point q);
Point project_along_leg(Point origin, Point dest, Point query, bool ceil_bias);

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened, bool senses_only = false, bool multi_via_only = false);

Stubs lay_stubs(World& world, std::vector<State>& states, std::vector<Lane>& lanes, const SearchSetup& setup, const std::set<int>& paired, Keeper& keeper, bool partial);
void lift(World& world, State& state);
std::string lift_paths(World& world, State& state, const std::vector<std::size_t>& walls);
std::map<std::string, std::size_t> lift_drops(World& world, State& plane, const std::vector<std::size_t>& walls);
Resumed resume(World& world, std::vector<State>& states);
std::map<std::size_t, std::size_t> rehome(World& world, const std::vector<std::size_t>& kept, const std::map<std::size_t, std::string>& sensing);
void renumber(State& state, const std::map<std::size_t, std::size_t>& moved);
void route_kelvin_sense_pairs(World& world, RunSetup& setup, std::vector<State>& states, RunReport& report);
std::size_t guard_straddled(World& world, std::vector<State>& states, const std::vector<std::pair<std::size_t, std::size_t>>& couples, const SearchSetup& setup, Keeper& keeper);
std::vector<PairBridge> bridge_redundant_pair_pads(World& world, std::vector<State>& states, const std::vector<std::pair<std::size_t, std::size_t>>& couples,
                                                   const std::vector<char>& settled, SearchSetup& search, Keeper& keeper, std::size_t& opened);

std::size_t snap_via_centers(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t weld_micro_stubs_and_pad_grazes(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t prune_dangling(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);

std::size_t snap_butt_joints(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t snap_open_tip_butt_joints(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t split_t_junctions(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t heal_acute_bends(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t final_dedup_and_merge(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);
std::size_t contract_sub_micron(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr);

struct PairReturnRecord {
    std::vector<std::size_t> via_ids;
    Point one{};
    Point two{};
    int plane = no_net;
    std::size_t low_ref = 0;
    std::size_t high_ref = 0;
    std::vector<std::size_t> ref_layers;
    Nm start_away = 0;
    double across_x = 0.0;
    double across_y = 0.0;
};

void stitch_pair_returns(World& world, const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items,
                         const std::string& name, RunReport& report, Keeper* keeper, bool record_bare,
                         std::vector<PairReturnRecord>* recorded = nullptr);
void stitch_returns(World& world, const PairResult& laid, const std::string& name, RunReport& report, Keeper& keeper,
                    std::vector<PairReturnRecord>* recorded = nullptr);
bool restitch_pair_return(World& world, PairReturnRecord& rec, const std::vector<Point>& spurned);
void stitch_bound_returns(World& world, const std::vector<State>& states, RunReport& report);
void stitch_signal_returns(World& world, const std::vector<State>& states, RunReport& report);

}
