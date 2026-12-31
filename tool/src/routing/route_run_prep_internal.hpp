#pragma once

#include "route_run_internal.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::route::run_detail {

struct Exit {
    std::size_t pad = 0;
    Point centre, end;
    bool along_x = false;
    Nm sign = 1, narrow = 0, length = 0;
    std::size_t rank = 0;
    bool same_net_run = false;
};

struct PlacedStub {
    std::vector<std::size_t> items;
    bool inward = false;
    bool drilled = false;
    bool lands = false;
};

struct KelvinPair {
    std::size_t state_a = 0, term_a = 0;
    std::size_t state_b = 0, term_b = 0;
    std::string owner_a, owner_b;
    std::string ic_ref, target_ref;
    double span = 0.0;
};

struct ExitChoice {
    std::size_t rep1 = 0, rep2 = 0;
    Point tip1{}, tip2{};
    bool has_shared = false;
    bool unobstructed = false;
    bool adjacent = false;
    bool chi_match = false;
    double forward = 0.0;
    double trans_sep = 0.0;
    double dist = 0.0;
};

struct NetBridge {
    bool ok = true;
    std::vector<Item> copper;
    double length = 0;
    std::size_t vias = 0;
};

struct BridgeCandidate {
    NetBridge first, second;
    std::size_t rep1 = 0, rep2 = 0;
    Point tip1{}, tip2{};
    bool corridor_clear = false;
    bool chirality_match = false;
    bool used_yield = false;
};

struct BridgeYield {
    std::size_t state_idx = 0, term_idx = 0;
    double dist = 0;
    std::vector<std::size_t> prev_stub;
};

struct BridgePlanContext {
    const Board& board;
    const State& one;
    const State& two;
    const std::vector<std::size_t>& g1;
    const std::vector<std::size_t>& g2;
    const std::vector<std::size_t>& g1_all;
    const std::vector<std::size_t>& g2_all;
    double cx = 0.0;
    double cy = 0.0;
    Point c_pt{};
    double ex = 1.0;
    double ey = 0.0;
    double tx_v = 0.0;
    double ty_v = 1.0;
    int chi_target = 0;
    std::vector<ExitChoice> exit_choices;
    ExitChoice chosen_exit{};
    Point d_front{};
    Point d_back{};
    Point d_trans{};
    Box keep_box{};
    bool has_corridor = false;
    Shape corridor_shape{};
    Nm back_base = std::numeric_limits<Nm>::min();
    Nm back_edge = std::numeric_limits<Nm>::min();
    Nm front_base = std::numeric_limits<Nm>::min();
    Nm front_edge = std::numeric_limits<Nm>::min();
    Nm u_edge_lo = std::numeric_limits<Nm>::max();
    Nm u_edge_hi = std::numeric_limits<Nm>::min();
    Nm clear_base = 0;
    Nm arch_max = 0;
    Nm dam = 0;
    std::vector<std::size_t> shared_layers;
    std::vector<std::pair<Nm, Nm>> rad_tries;

    Nm proj_back(Point pt) const { return pt.x * d_back.x + pt.y * d_back.y; }
    Nm proj_trans(Point pt) const { return pt.x * d_trans.x + pt.y * d_trans.y; }
    Point make_pt(Nm b_coord, Nm u_coord) const {
        return {d_back.x * b_coord + d_trans.x * u_coord, d_back.y * b_coord + d_trans.y * u_coord};
    }
    int chi_of(Point p_pt, Point n_pt) const {
        const double cv = ex * static_cast<double>(p_pt.y - n_pt.y) - ey * static_cast<double>(p_pt.x - n_pt.x);
        if (cv > constants::stub_step.value) return 1;
        if (cv < -constants::stub_step.value) return -1;
        return 0;
    }
};

std::optional<Conflict> shut_by(const World& world, const Exit& exit);
std::vector<Exit> crowded_exits(const World& world, bool turn);
std::vector<std::size_t> reach_of(const World& world, int net, const std::vector<std::size_t>& from,
                                  const std::set<std::size_t>& copper, std::set<std::size_t>& pads);

std::vector<std::size_t> turned_in_escape(World& world, const SearchSetup& setup, const Exit& exit, bool to_plane,
                                          const std::vector<std::size_t>& planted);
std::vector<std::size_t> turned_out_plane_escape(World& world, const SearchSetup& setup, const Exit& exit);
bool try_vip_plane_stub(World& world, const SearchSetup& setup, const NetClass& entry, std::size_t id,
                        const Exit& exit, PlacedStub& placed);
bool try_outer_stub_via(World& world, const SearchSetup& setup, const State& state, const NetClass& entry,
                        const Exit& exit, const Item& laid, const std::map<std::size_t, Item>& stub_of,
                        PlacedStub& placed);
void lay_bga_fanout(World& world, const SearchSetup& setup, std::vector<State>& states,
                    const std::set<int>& paired, Keeper& keeper, std::vector<Lane>& lanes, Stubs& made);

std::string bridge_part_of_owner(const std::string& owner);
std::string bridge_part_of(const Board& board, const Terminal& terminal);
bool bridge_within_reach(const Job& job, const std::vector<std::size_t>& group);
std::map<std::string, std::vector<std::size_t>> bridge_parts_of(const Board& board, const Job& job);

std::optional<BridgePlanContext> build_bridge_plan_context(const World& world, const State& one, const State& two,
                                                           const std::string& part, const std::vector<std::size_t>& g1,
                                                           const std::vector<std::size_t>& g2,
                                                           const std::vector<std::size_t>& g1_all,
                                                           const std::vector<std::size_t>& g2_all);

bool bridge_corridor_clear(const BridgePlanContext& ctx, const NetBridge& a, const NetBridge& b);
void run_analytic_planar_bridges(World& world, const SearchSetup& search, const BridgePlanContext& ctx,
                                 bool used_yield, std::vector<BridgeCandidate>& candidates);

}
