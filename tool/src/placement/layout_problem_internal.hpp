#pragma once

#include "schgen/layout_problem.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/roles.hpp"

#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::problem_detail {

struct DividerNode {
    std::size_t ic = 0;
    int net = no_net;
    std::vector<std::size_t> members;
};

struct GateDriveNode {
    std::size_t ic = 0, fet = 0;
    int ic_net = no_net, fet_net = no_net;
    std::vector<std::size_t> members;
};

struct OwnershipContext {
    Problem& problem;
    const Placement& placement;
    const HoldPolicy& policy;
    const Intent& intent;
    std::size_t count = 0;
    Nm default_loop_reach = 0;
    std::vector<std::optional<std::size_t>> contracted = {};
    std::vector<const Claim*> claimed = {};
    std::vector<bool> released = {};
    std::vector<char> on_path = {};
    std::vector<PadGap> holds = {};
    std::map<int, std::pair<std::size_t, std::size_t>> crystal_signal_nets = {};
    std::vector<char> diff_net = {};
    std::vector<DividerNode> divider_nodes = {};
    std::vector<std::optional<std::size_t>> divider_of = {};
    std::vector<GateDriveNode> gate_drive_nodes = {};
    std::vector<std::optional<std::size_t>> gate_drive_of = {};
};

bool is_small_part(const Problem& problem, std::size_t part);
std::vector<std::size_t> unique_non_tp_parts(const Problem& problem, std::size_t net);
bool gate_disqualifies(const Part& item);
std::optional<std::size_t> pad_name_slot(const Problem& problem, std::size_t part, std::size_t pad);
std::vector<std::size_t> shared_names(const Problem& problem, std::size_t owner, int net);
std::vector<std::size_t> member_slots_for(const Problem& problem, std::size_t member, std::size_t owner,
                                          const std::vector<std::size_t>& anchor_names);
bool allows_face(const OwnershipContext& ctx, std::size_t part, Face face);
bool can_match_face(const OwnershipContext& ctx, std::size_t first, std::size_t second);
void add_own(OwnershipContext& ctx, std::size_t part, std::size_t owner, std::vector<std::size_t> names,
             Nm reach, bool same_face = false, bool or_under = false, bool first = false,
             LoopTier hot_tier = LoopTier::standard);
void add_soft_tie(OwnershipContext& ctx, std::size_t part, std::size_t anchor,
                  std::vector<std::size_t> names, Nm reach, bool same_face);
std::vector<std::pair<std::size_t, int>> find_peers(const Problem& problem, std::size_t part,
                                                    Category category, bool same_group);
std::optional<std::tuple<std::size_t, int, int>> local_ic_loop(const OwnershipContext& ctx, std::size_t part);
std::optional<std::tuple<std::size_t, std::size_t, int>> crystal_load_cap(const OwnershipContext& ctx,
                                                                          std::size_t part);
std::optional<std::tuple<std::size_t, int, Category, Category>> series_rc_partner(const OwnershipContext& ctx,
                                                                                  std::size_t part);
void emit_local_ic_loop(OwnershipContext& ctx, std::size_t part, std::size_t ic, int net_a, int net_b,
                        Nm loop_reach, bool match_face, bool first, LoopTier hot_tier);

void init_ownership_context(OwnershipContext& ctx);
void apply_path_links(OwnershipContext& ctx);
void build_crystal_signal_nets(OwnershipContext& ctx);
void build_divider_nodes(OwnershipContext& ctx);
void build_gate_drive_nodes(OwnershipContext& ctx);
void assign_all_parts_ownership(OwnershipContext& ctx);
void emit_divider_couplings(OwnershipContext& ctx);
void emit_gate_drive_couplings(OwnershipContext& ctx);
void emit_diff_pair_couplings(OwnershipContext& ctx);

}
