#include "route_run_state_internal.hpp"

#include <algorithm>
#include <limits>
#include <numeric>
#include <set>

namespace schgen::route::run_detail {

namespace {

struct HotSeed {
    std::size_t pad_id = 0;
    Point centre{};
    std::vector<std::size_t> direct_items;
    std::vector<std::size_t> surface_items;
    double amps = 0.0;
};

struct HotJoinedAnchor {
    std::size_t pad_id = 0;
    Point centre{};
    std::vector<std::size_t> direct_items;
    std::vector<std::size_t> surface_items;
};

bool is_outer_signal_smd(const PlaneCtx& ctx, const Item& pad) {
    return pad.kind == ItemKind::pad && pad.first == pad.last &&
           (pad.first == 0 || pad.first + 1 == ctx.board.rules.layers.size()) &&
           ctx.board.rules.layers[pad.first].kind == LayerKind::signal &&
           ctx.board.routable(ctx.job.net, pad.first);
}

std::optional<std::size_t> outer_smd_pad_id(const PlaneCtx& ctx, std::size_t t) {
    std::optional<std::size_t> best_id;
    double best_area = 0.0;
    for (const std::size_t id : ctx.job.terminals[t].items) {
        const Item& pad = ctx.board.fixed[id];
        if (!is_outer_signal_smd(ctx, pad) || pad.owner.empty()) continue;
        const double area = box_area(pad.shape.bound());
        if (!best_id || area > best_area) {
            best_id = id;
            best_area = area;
        }
    }
    return best_id;
}

bool is_hot_seed_pad(const PlaneCtx& ctx, const CompPadsMap& comp_pads, const Item& pad) {
    const std::size_t dot = pad.owner.find('.');
    if (dot == std::string::npos || dot == 0) return false;
    const auto pit = comp_pads.find(pad.owner.substr(0, dot));
    if (pit == comp_pads.end()) return false;
    if (pit->second.size() == 2) {
        std::size_t own_count = 0, other_count = 0;
        bool all_smd = true;
        for (const Item* other : pit->second) {
            if (other->first != other->last) all_smd = false;
            if (other->net == ctx.job.net) ++own_count;
            else if (ctx.board.references.count(other->net) == 0) ++other_count;
        }
        return all_smd && own_count == 1 && other_count == 1;
    }
    return pit->second.size() > 2;
}

void collect_terminal_hot_seeds(const PlaneCtx& ctx, const CompPadsMap& comp_pads,
                                std::vector<std::optional<std::size_t>>& smd_pad,
                                std::vector<char>& is_shunt_cap, std::vector<HotSeed>& hot_seeds) {
    for (std::size_t t = 0; t < ctx.job.terminals.size(); ++t) {
        if (!ctx.state.taps.empty() && !ctx.state.taps[t].empty()) continue;
        const bool t_done = ctx.state.done[t] != 0 || reaches_own_plane(ctx.world, ctx.job.net, ctx.job.terminals[t].items);
        if (!t_done) continue;
        smd_pad[t] = outer_smd_pad_id(ctx, t);
        if (!smd_pad[t]) continue;
        const Item& pad = ctx.board.fixed[*smd_pad[t]];
        const std::size_t dot = pad.owner.find('.');
        if (dot == std::string::npos || dot == 0) continue;
        const auto pit = comp_pads.find(pad.owner.substr(0, dot));
        if (pit == comp_pads.end()) continue;
        if (pit->second.size() == 2) {
            std::size_t own_count = 0, ref_count = 0, other_count = 0;
            bool all_smd = true;
            for (const Item* other : pit->second) {
                if (other->first != other->last) all_smd = false;
                if (other->net == ctx.job.net) ++own_count;
                else if (ctx.board.references.count(other->net) != 0) ++ref_count;
                else ++other_count;
            }
            if (all_smd && own_count == 1 && ref_count == 1 && ctx.job.terminals[t].items.size() == 1) {
                is_shunt_cap[t] = 1;
            } else if (all_smd && own_count == 1 && other_count == 1) {
                hot_seeds.push_back({*smd_pad[t], ctx.job.terminals[t].centre, ctx.job.terminals[t].items,
                                     terminal_with_stubs(ctx.state, t), plane_part_amps(ctx, t)});
            }
        } else if (pit->second.size() > 2) {
            hot_seeds.push_back({*smd_pad[t], ctx.job.terminals[t].centre, ctx.job.terminals[t].items,
                                 terminal_with_stubs(ctx.state, t), plane_part_amps(ctx, t)});
        }
    }
}

void collect_planted_hot_seeds(const PlaneCtx& ctx, const CompPadsMap& comp_pads,
                               std::vector<HotSeed>& hot_seeds) {
    if (ctx.job.planted.empty()) return;
    std::map<std::string, double> all_part_amps = ctx.part_total_amps;
    std::vector<std::string> planted_owners;
    std::map<std::string, std::size_t> planted_best_pad;
    std::map<std::string, double> planted_best_area;
    for (const std::size_t id : ctx.job.planted) {
        const Item& pad = ctx.board.fixed[id];
        if (pad.kind != ItemKind::pad || pad.owner.empty()) continue;
        const BranchNode bn = branch_node(ctx.board, pad, pads_named(ctx.board, pad));
        const double cur = bn.fed + bn.drawn;
        if (cur > 0.0) {
            const std::string ref = part_prefix(pad.owner);
            if (!ref.empty()) all_part_amps[ref] += cur;
        }
        if (!is_outer_signal_smd(ctx, pad) || ctx.board.taps.count(pad.owner) != 0) continue;
        const double area = box_area(pad.shape.bound());
        const auto [it, inserted] = planted_best_pad.emplace(pad.owner, id);
        if (inserted) {
            planted_owners.push_back(pad.owner);
            planted_best_area[pad.owner] = area;
        } else if (area > planted_best_area[pad.owner]) {
            it->second = id;
            planted_best_area[pad.owner] = area;
        }
    }
    for (const std::string& owner : planted_owners) {
        const std::size_t seed_pad_id = planted_best_pad[owner];
        const Item& pad = ctx.board.fixed[seed_pad_id];
        if (!is_hot_seed_pad(ctx, comp_pads, pad)) continue;
        double pin_cur = 0.0;
        if (const auto pit = ctx.board.pin_current.find(pad.owner);
            pit != ctx.board.pin_current.end() && ctx.board.taps.count(pad.owner) == 0) {
            pin_cur = std::abs(pit->second);
        }
        const auto p_it = all_part_amps.find(part_prefix(pad.owner));
        const double seed_amps = p_it == all_part_amps.end() ? pin_cur : std::max(pin_cur, p_it->second);
        hot_seeds.push_back({seed_pad_id, centre_of(pad), {seed_pad_id}, {seed_pad_id}, seed_amps});
    }
}

std::vector<std::size_t> grow_hot_loop_pool(const PlaneCtx& ctx, std::size_t seed_pad_id, std::size_t face_a,
                                            const std::vector<std::optional<std::size_t>>& smd_pad,
                                            const std::vector<char>& is_shunt_cap) {
    const double reach = constants::power_cap_bridge_reach.value;
    const double cluster_span = constants::power_cap_cluster_span.value;
    const Box box_a = ctx.board.fixed[seed_pad_id].shape.bound();
    std::vector<std::size_t> member_pads{seed_pad_id};
    std::set<std::size_t> in_cluster;
    std::vector<std::size_t> pool;
    bool grew = true;
    while (grew) {
        grew = false;
        for (std::size_t b = 0; b < ctx.job.terminals.size(); ++b) {
            if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || !smd_pad[b]) continue;
            const Item& pad_b = ctx.board.fixed[*smd_pad[b]];
            if (pad_b.first != face_a || pad_b.last != face_a) continue;
            const Box box_b = pad_b.shape.bound();
            if (box_gap(box_a, box_b) > cluster_span) continue;
            const bool near_member = std::any_of(member_pads.begin(), member_pads.end(), [&](std::size_t m_pad_id) {
                return box_gap(ctx.board.fixed[m_pad_id].shape.bound(), box_b) <= reach;
            });
            if (!near_member) continue;
            in_cluster.insert(b);
            member_pads.push_back(*smd_pad[b]);
            pool.push_back(b);
            grew = true;
        }
    }
    return pool;
}

bool try_link_hot_cap(PlaneCtx& ctx, const HotSeed& seed, std::size_t u, std::size_t u_pad, std::size_t face_a,
                      std::size_t best_j, Nm hot_floor, const std::vector<HotJoinedAnchor>& joined_anchors,
                      const std::vector<std::size_t>& targets, std::vector<std::size_t>& u_ids, double& u_len) {
    const double reach = constants::power_cap_bridge_reach.value;
    const Box box_u = ctx.board.fixed[u_pad].shape.bound();
    SearchSetup link_s = ctx.setup.search;
    const double amps_u = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[u];
    link_s.amps = std::max(amps_u, seed.amps);
    link_s.min_track = std::max(link_s.min_track, hot_floor);
    if (ctx.is_bulk && seed.amps >= constants::power_redundant_via_amps.value) {
        link_s.min_track = std::max(link_s.min_track, ctx.bulk_min_w);
    }
    const std::size_t u_mark = ctx.world.mark();
    for (const std::size_t j : targets) {
        const HotJoinedAnchor& target = joined_anchors[j];
        if (j != best_j && box_gap(box_u, ctx.board.fixed[target.pad_id].shape.bound()) > reach) break;
        if (connected_pads_on_layer(ctx.world, ctx.job.net, u_pad, target.pad_id, face_a)) return true;
        const bool clamp_v = (target.pad_id == seed.pad_id);
        if (try_bridge_surface_or_direct(ctx.world, ctx.job.net, ctx.opened, ctx.job.terminals[u].items,
                                         target.direct_items, terminal_with_stubs(ctx.state, u), target.surface_items,
                                         ctx.job.terminals[u].centre, target.centre, face_a, link_s, clamp_v,
                                         hot_floor, u_ids, u_len)) {
            const std::vector<std::size_t> check_ids = copper_from(ctx.world, ctx.job.net, {target.pad_id});
            if (connected_pads_on_layer(ctx.world, ctx.job.net, u_pad, target.pad_id, face_a) &&
                ctx.world.pour_holds(ctx.job.net) &&
                load_of(ctx.world, check_ids, BranchCluster::finished).sound &&
                plane_cluster_sound(ctx.world, ctx.job.net, {target.pad_id}, ctx.total_stated)) {
                return true;
            }
        }
        ctx.world.rollback(u_mark);
        u_ids.clear();
    }
    ctx.world.rollback(u_mark);
    return false;
}

void link_hot_loop_seed(PlaneCtx& ctx, const HotSeed& seed, const std::vector<std::optional<std::size_t>>& smd_pad,
                        const std::vector<char>& is_shunt_cap) {
    if (!ctx.world.present(seed.pad_id)) return;
    const std::size_t face_a = ctx.board.fixed[seed.pad_id].first;
    std::vector<std::size_t> pool = grow_hot_loop_pool(ctx, seed.pad_id, face_a, smd_pad, is_shunt_cap);
    if (pool.empty()) return;
    const Nm hot_floor = std::min(ctx.entry.track, static_cast<Nm>(hot_loop_bridge_min_track.value));
    std::vector<HotJoinedAnchor> joined_anchors{{seed.pad_id, seed.centre, seed.direct_items, seed.surface_items}};
    for (std::size_t idx = pool.size(); idx > 0; --idx) {
        const std::size_t t = pool[idx - 1];
        if (connected_pads_on_layer(ctx.world, ctx.job.net, *smd_pad[t], seed.pad_id, face_a)) {
            joined_anchors.push_back({*smd_pad[t], ctx.job.terminals[t].centre, ctx.job.terminals[t].items,
                                      terminal_with_stubs(ctx.state, t)});
            pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(idx - 1));
        }
    }
    while (!pool.empty()) {
        std::size_t best_idx = pool.size(), best_j = 0;
        double best_g = std::numeric_limits<double>::max();
        for (std::size_t idx = 0; idx < pool.size(); ++idx) {
            const Box box_u = ctx.board.fixed[*smd_pad[pool[idx]]].shape.bound();
            for (std::size_t j = 0; j < joined_anchors.size(); ++j) {
                const double g = box_gap(box_u, ctx.board.fixed[joined_anchors[j].pad_id].shape.bound());
                if (g < best_g) {
                    best_g = g;
                    best_idx = idx;
                    best_j = j;
                }
            }
        }
        if (best_idx == pool.size()) break;
        const std::size_t u = pool[best_idx];
        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
        const Box box_u = ctx.board.fixed[*smd_pad[u]].shape.bound();
        std::vector<std::size_t> targets(joined_anchors.size());
        std::iota(targets.begin(), targets.end(), std::size_t{0});
        std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
            const double gl = box_gap(box_u, ctx.board.fixed[joined_anchors[lhs].pad_id].shape.bound());
            const double gr = box_gap(box_u, ctx.board.fixed[joined_anchors[rhs].pad_id].shape.bound());
            if (gl != gr) return gl < gr;
            return length_of(ctx.job.terminals[u].centre, joined_anchors[lhs].centre) <
                   length_of(ctx.job.terminals[u].centre, joined_anchors[rhs].centre);
        });
        std::vector<std::size_t> u_ids;
        double u_len = 0.0;
        if (!try_link_hot_cap(ctx, seed, u, *smd_pad[u], face_a, best_j, hot_floor, joined_anchors, targets, u_ids, u_len)) {
            continue;
        }
        joined_anchors.push_back({*smd_pad[u], ctx.job.terminals[u].centre, ctx.job.terminals[u].items,
                                  terminal_with_stubs(ctx.state, u)});
        if (!u_ids.empty()) {
            ctx.state.outcome.length += u_len;
            ctx.state.items.insert(ctx.state.items.end(), u_ids.begin(), u_ids.end());
            ctx.state.drops[u].insert(ctx.state.drops[u].end(), u_ids.begin(), u_ids.end());
        }
    }
}

}

void bridge_hot_loop_power_caps(PlaneCtx& ctx) {
    if (ctx.setup.drops_alone || ctx.senses_only || ctx.multi_via_only ||
        ctx.board.references.count(ctx.job.net) != 0) return;
    const CompPadsMap comp_pads = build_comp_pads(ctx.board);
    std::vector<std::optional<std::size_t>> smd_pad(ctx.job.terminals.size());
    std::vector<char> is_shunt_cap(ctx.job.terminals.size(), 0);
    std::vector<HotSeed> hot_seeds;
    collect_terminal_hot_seeds(ctx, comp_pads, smd_pad, is_shunt_cap, hot_seeds);
    collect_planted_hot_seeds(ctx, comp_pads, hot_seeds);
    if (std::none_of(is_shunt_cap.begin(), is_shunt_cap.end(), [](char c) { return c != 0; }) || hot_seeds.empty()) {
        return;
    }
    for (const HotSeed& seed : hot_seeds) link_hot_loop_seed(ctx, seed, smd_pad, is_shunt_cap);
}

}
