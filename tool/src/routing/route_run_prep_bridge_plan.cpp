#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

void compute_bridge_centroid(const State& one, const State& two, const std::vector<std::size_t>& g1_all,
                             const std::vector<std::size_t>& g2_all, BridgePlanContext& ctx) {
    double cx = 0.0, cy = 0.0;
    std::size_t c_cnt = 0;
    for (const std::size_t t : g1_all) {
        cx += static_cast<double>(one.job.terminals[t].centre.x);
        cy += static_cast<double>(one.job.terminals[t].centre.y);
        ++c_cnt;
    }
    for (const std::size_t t : g2_all) {
        cx += static_cast<double>(two.job.terminals[t].centre.x);
        cy += static_cast<double>(two.job.terminals[t].centre.y);
        ++c_cnt;
    }
    if (c_cnt > 0) {
        cx /= static_cast<double>(c_cnt);
        cy /= static_cast<double>(c_cnt);
    }
    ctx.cx = cx;
    ctx.cy = cy;
    ctx.c_pt = {static_cast<Nm>(std::llround(cx)), static_cast<Nm>(std::llround(cy))};
}

void compute_bridge_direction(const Board& board, const State& one, const State& two, const std::string& part,
                              BridgePlanContext& ctx, bool& has_partner, Point& partner_pos, Point& partner_neg) {
    std::vector<std::size_t> other_one, other_two;
    for (std::size_t t = 0; t < one.job.terminals.size(); ++t)
        if (bridge_part_of(board, one.job.terminals[t]) != part) other_one.push_back(t);
    for (std::size_t t = 0; t < two.job.terminals.size(); ++t)
        if (bridge_part_of(board, two.job.terminals[t]) != part) other_two.push_back(t);
    struct PartnerMatch {
        std::size_t i = 0, j = 0;
        bool same_part = false;
        double apart = 0.0;
    };
    std::vector<PartnerMatch> pm;
    for (std::size_t i = 0; i < other_one.size(); ++i)
        for (std::size_t j = 0; j < other_two.size(); ++j) {
            const Terminal& t1 = one.job.terminals[other_one[i]];
            const Terminal& t2 = two.job.terminals[other_two[j]];
            pm.push_back({i, j, bridge_part_of(board, t1) == bridge_part_of(board, t2), length_of(t1.centre, t2.centre)});
        }
    std::sort(pm.begin(), pm.end(), [](const PartnerMatch& a, const PartnerMatch& b) {
        if (a.same_part != b.same_part) return a.same_part;
        return a.apart < b.apart;
    });
    std::vector<char> used_o1(other_one.size(), 0), used_o2(other_two.size(), 0);
    double best_partner_d = std::numeric_limits<double>::max();
    const double max_apart = 2.0 * constants::breakout_reach.value;
    for (const PartnerMatch& cand : pm) {
        if (used_o1[cand.i] || used_o2[cand.j]) continue;
        if (!cand.same_part && cand.apart > max_apart && !(other_one.size() == 1 && other_two.size() == 1)) continue;
        used_o1[cand.i] = used_o2[cand.j] = 1;
        const Point pp = one.job.terminals[other_one[cand.i]].centre;
        const Point pn = two.job.terminals[other_two[cand.j]].centre;
        const double d = length_of(ctx.c_pt, Point{(pp.x + pn.x) / 2, (pp.y + pn.y) / 2});
        if (!has_partner || d < best_partner_d) {
            has_partner = true;
            best_partner_d = d;
            partner_pos = pp;
            partner_neg = pn;
        }
    }
}

void resolve_bridge_axes(const Board& board, const std::string& part, bool has_partner, Point partner_pos,
                         Point partner_neg, BridgePlanContext& ctx) {
    bool has_dir = false;
    if (has_partner) {
        const double tx_m = static_cast<double>(partner_pos.x + partner_neg.x) / 2.0 - ctx.cx;
        const double ty_m = static_cast<double>(partner_pos.y + partner_neg.y) / 2.0 - ctx.cy;
        const double norm = std::hypot(tx_m, ty_m);
        if (norm > 0.0) {
            ctx.ex = tx_m / norm;
            ctx.ey = ty_m / norm;
            has_dir = true;
        }
    }
    if (!has_dir) {
        double px = 0.0, py = 0.0;
        std::size_t p_cnt = 0;
        for (const Item& it : board.fixed)
            if (it.kind == ItemKind::pad && bridge_part_of_owner(it.owner) == part) {
                const Point pc = centre_of(it);
                px += static_cast<double>(pc.x);
                py += static_cast<double>(pc.y);
                ++p_cnt;
            }
        if (p_cnt > 0) {
            const double dx_p = ctx.cx - px / static_cast<double>(p_cnt);
            const double dy_p = ctx.cy - py / static_cast<double>(p_cnt);
            const double norm = std::hypot(dx_p, dy_p);
            if (norm > 0.0) {
                ctx.ex = dx_p / norm;
                ctx.ey = dy_p / norm;
            }
        }
    }
    ctx.tx_v = -ctx.ey;
    ctx.ty_v = ctx.ex;
    ctx.chi_target = has_partner ? ctx.chi_of(partner_pos, partner_neg) : 0;
}

void collect_exit_choices(const World& world, BridgePlanContext& ctx) {
    const Board& board = world.board();
    if (!ctx.g1_all.empty() && !ctx.g2_all.empty()) {
        for (const std::size_t t1 : ctx.g1_all) {
            const Item& p1 = board.fixed[ctx.one.job.terminals[t1].items.front()];
            const Point c1 = ctx.one.job.terminals[t1].centre;
            for (const std::size_t t2 : ctx.g2_all) {
                const Item& p2 = board.fixed[ctx.two.job.terminals[t2].items.front()];
                const Point c2 = ctx.two.job.terminals[t2].centre;
                bool shared = false, unobs = false;
                for (std::size_t layer = std::max(p1.first, p2.first); layer <= std::min(p1.last, p2.last); ++layer) {
                    if (board.rules.layers[layer].kind != LayerKind::signal || !board.routable(ctx.one.job.net, layer) || !board.routable(ctx.two.job.net, layer))
                        continue;
                    shared = true;
                    bool layer_clear = true;
                    const Item probe{ItemKind::track, no_net, layer, layer, capsule(c1, c2, 0), 0, {}, 0};
                    world.each_meeting(probe, [&](std::size_t fid) -> bool {
                        if (fid >= board.fixed.size()) return true;
                        const Item& other = world.item(fid);
                        if (other.kind == ItemKind::pad && other.net != ctx.one.job.net && other.net != ctx.two.job.net) {
                            layer_clear = false;
                            return false;
                        }
                        return true;
                    });
                    if (layer_clear) unobs = true;
                }
                const double mx = static_cast<double>(c1.x + c2.x) / 2.0 - ctx.cx;
                const double my = static_cast<double>(c1.y + c2.y) / 2.0 - ctx.cy;
                const double fwd = ctx.ex * mx + ctx.ey * my;
                const double tsep = std::abs(ctx.tx_v * static_cast<double>(c1.x - c2.x) + ctx.ty_v * static_cast<double>(c1.y - c2.y));
                const bool cm = ctx.chi_target == 0 || ctx.chi_of(c1, c2) == ctx.chi_target;
                ctx.exit_choices.push_back({t1, t2, c1, c2, shared, unobs, false, cm, fwd, tsep, length_of(c1, c2)});
            }
        }
        double min_dist = std::numeric_limits<double>::max();
        for (const ExitChoice& ec : ctx.exit_choices)
            if (ec.has_shared && ec.unobstructed) min_dist = std::min(min_dist, ec.dist);
        if (min_dist == std::numeric_limits<double>::max())
            for (const ExitChoice& ec : ctx.exit_choices)
                if (ec.has_shared) min_dist = std::min(min_dist, ec.dist);
        for (ExitChoice& ec : ctx.exit_choices)
            ec.adjacent = ec.has_shared && ec.unobstructed && ec.dist <= min_dist + constants::stub_step.value;
    } else if (!ctx.g1_all.empty()) {
        for (const std::size_t t1 : ctx.g1_all) {
            const Point c1 = ctx.one.job.terminals[t1].centre;
            const double fwd = ctx.ex * (static_cast<double>(c1.x) - ctx.cx) + ctx.ey * (static_cast<double>(c1.y) - ctx.cy);
            ctx.exit_choices.push_back({t1, 0, c1, c1, true, true, true, true, fwd, 0.0, 0.0});
        }
    } else if (!ctx.g2_all.empty()) {
        for (const std::size_t t2 : ctx.g2_all) {
            const Point c2 = ctx.two.job.terminals[t2].centre;
            const double fwd = ctx.ex * (static_cast<double>(c2.x) - ctx.cx) + ctx.ey * (static_cast<double>(c2.y) - ctx.cy);
            ctx.exit_choices.push_back({0, t2, c2, c2, true, true, true, true, fwd, 0.0, 0.0});
        }
    }
}

void init_corridor_and_bounds(BridgePlanContext& ctx) {
    const Board& board = ctx.board;
    const NetClass& nc_one = board.rules.classes[board.nets[static_cast<std::size_t>(ctx.one.job.net)].net_class];
    const NetClass& nc_two = board.rules.classes[board.nets[static_cast<std::size_t>(ctx.two.job.net)].net_class];
    std::stable_sort(ctx.exit_choices.begin(), ctx.exit_choices.end(), [](const ExitChoice& a, const ExitChoice& b) {
        if (a.has_shared != b.has_shared) return a.has_shared;
        if (a.unobstructed != b.unobstructed) return a.unobstructed;
        if (a.adjacent != b.adjacent) return a.adjacent;
        if (a.chi_match != b.chi_match) return a.chi_match;
        if (std::abs(a.forward - b.forward) > constants::stub_step.value) return a.forward > b.forward;
        if (std::abs(a.trans_sep - b.trans_sep) > constants::stub_step.value) return a.trans_sep < b.trans_sep;
        return a.dist < b.dist;
    });
    ctx.chosen_exit = ctx.exit_choices.front();
    ctx.d_front = std::abs(ctx.ex) >= std::abs(ctx.ey) ? Point{ctx.ex >= 0.0 ? 1 : -1, 0} : Point{0, ctx.ey >= 0.0 ? 1 : -1};
    ctx.d_back = {-ctx.d_front.x, -ctx.d_front.y};
    ctx.d_trans = ctx.d_back.x != 0 ? Point{0, 1} : Point{1, 0};
    std::optional<Box> exit_bound;
    const auto grow_exit = [&](const std::vector<std::size_t>& ids) {
        for (const std::size_t id : ids) {
            const Box b = board.fixed[id].shape.bound();
            exit_bound = exit_bound ? layout::united(*exit_bound, b) : b;
        }
    };
    if (!ctx.g1_all.empty()) grow_exit(ctx.one.job.terminals[ctx.chosen_exit.rep1].items);
    if (!ctx.g2_all.empty()) grow_exit(ctx.two.job.terminals[ctx.chosen_exit.rep2].items);
    if (exit_bound) {
        const Nm gap = std::max({nc_one.clearance, nc_two.clearance, static_cast<Nm>(constants::stub_step.value)});
        const Nm depth = static_cast<Nm>(constants::bridge_exit_clear.value);
        if (ctx.d_front.x > 0) ctx.keep_box = {exit_bound->x1 + gap, exit_bound->y0, exit_bound->x1 + gap + depth, exit_bound->y1};
        else if (ctx.d_front.x < 0) ctx.keep_box = {exit_bound->x0 - gap - depth, exit_bound->y0, exit_bound->x0 - gap, exit_bound->y1};
        else if (ctx.d_front.y > 0) ctx.keep_box = {exit_bound->x0, exit_bound->y1 + gap, exit_bound->x1, exit_bound->y1 + gap + depth};
        else ctx.keep_box = {exit_bound->x0, exit_bound->y0 - gap - depth, exit_bound->x1, exit_bound->y0 - gap};
        ctx.keep_box.x0 = std::max(ctx.keep_box.x0, board.outline.x0);
        ctx.keep_box.y0 = std::max(ctx.keep_box.y0, board.outline.y0);
        ctx.keep_box.x1 = std::min(ctx.keep_box.x1, board.outline.x1);
        ctx.keep_box.y1 = std::min(ctx.keep_box.y1, board.outline.y1);
        ctx.has_corridor = ctx.keep_box.x1 > ctx.keep_box.x0 && ctx.keep_box.y1 > ctx.keep_box.y0;
    }
    ctx.corridor_shape = ctx.has_corridor ? rectangle(ctx.keep_box) : Shape{};
}

void measure_bridge_pads_and_layers(BridgePlanContext& ctx) {
    const Board& board = ctx.board;
    const NetClass& nc_one = board.rules.classes[board.nets[static_cast<std::size_t>(ctx.one.job.net)].net_class];
    const NetClass& nc_two = board.rules.classes[board.nets[static_cast<std::size_t>(ctx.two.job.net)].net_class];
    const auto measure_pads = [&](const State& st, const std::vector<std::size_t>& group) {
        for (const std::size_t t : group) {
            const Nm cb = ctx.proj_back(st.job.terminals[t].centre);
            ctx.back_base = std::max(ctx.back_base, cb);
            ctx.front_base = std::max(ctx.front_base, -cb);
            for (const std::size_t pid : st.job.terminals[t].items) {
                const Box b = board.fixed[pid].shape.bound();
                const std::array corners{Point{b.x0, b.y0}, Point{b.x1, b.y0}, Point{b.x1, b.y1}, Point{b.x0, b.y1}};
                for (const Point pt : corners) {
                    const Nm pb_c = ctx.proj_back(pt);
                    ctx.back_edge = std::max(ctx.back_edge, pb_c);
                    ctx.front_edge = std::max(ctx.front_edge, -pb_c);
                    ctx.u_edge_lo = std::min(ctx.u_edge_lo, ctx.proj_trans(pt));
                    ctx.u_edge_hi = std::max(ctx.u_edge_hi, ctx.proj_trans(pt));
                }
            }
        }
    };
    measure_pads(ctx.one, ctx.g1_all);
    measure_pads(ctx.two, ctx.g2_all);
    ctx.clear_base = std::max(nc_one.clearance, nc_two.clearance);
    ctx.arch_max = static_cast<Nm>(constants::bridge_arch_max.value);
    ctx.dam = static_cast<Nm>(constants::mask_dam_gap.value);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
        bool ok = true;
        for (const std::size_t t : ctx.g1) {
            const Item& p = board.fixed[ctx.one.job.terminals[t].items.front()];
            if (layer < p.first || layer > p.last || !board.routable(ctx.one.job.net, layer)) ok = false;
        }
        for (const std::size_t t : ctx.g2) {
            const Item& p = board.fixed[ctx.two.job.terminals[t].items.front()];
            if (layer < p.first || layer > p.last || !board.routable(ctx.two.job.net, layer)) ok = false;
        }
        if (ok) ctx.shared_layers.push_back(layer);
    }
    const auto min_pad_dim = [&](const State& st, const std::vector<std::size_t>& group) {
        Nm best_d = std::numeric_limits<Nm>::max();
        for (const std::size_t t : group)
            for (const std::size_t pid : st.job.terminals[t].items) {
                const Box b = board.fixed[pid].shape.bound();
                best_d = std::min(best_d, std::min(b.x1 - b.x0, b.y1 - b.y0));
            }
        return best_d;
    };
    const Nm base_w1 = nc_one.pair_width > 0 ? nc_one.pair_width : nc_one.track;
    const Nm base_w2 = nc_two.pair_width > 0 ? nc_two.pair_width : nc_two.track;
    const Nm neck_w1 = ctx.g1.empty() ? base_w1 : std::max(board.rules.least_track, std::min(base_w1, min_pad_dim(ctx.one, ctx.g1)));
    const Nm neck_w2 = ctx.g2.empty() ? base_w2 : std::max(board.rules.least_track, std::min(base_w2, min_pad_dim(ctx.two, ctx.g2)));
    ctx.rad_tries.emplace_back((base_w1 + 1) / 2, (base_w2 + 1) / 2);
    if (neck_w1 < base_w1 || neck_w2 < base_w2) ctx.rad_tries.emplace_back((neck_w1 + 1) / 2, (neck_w2 + 1) / 2);
}

}

std::string bridge_part_of_owner(const std::string& owner) {
    const std::size_t dot = owner.find('.');
    return dot == std::string::npos ? std::string() : owner.substr(0, dot);
}

std::string bridge_part_of(const Board& board, const Terminal& terminal) {
    return bridge_part_of_owner(board.fixed[terminal.items.front()].owner);
}

bool bridge_within_reach(const Job& job, const std::vector<std::size_t>& group) {
    if (group.size() < 2) return false;
    for (std::size_t a = 0; a < group.size(); ++a)
        for (std::size_t b = a + 1; b < group.size(); ++b)
            if (length_of(job.terminals[group[a]].centre, job.terminals[group[b]].centre) > constants::breakout_reach.value) return false;
    return true;
}

std::map<std::string, std::vector<std::size_t>> bridge_parts_of(const Board& board, const Job& job) {
    std::map<std::string, std::vector<std::size_t>> parts;
    for (std::size_t t = 0; t < job.terminals.size(); ++t) {
        const std::string p = bridge_part_of(board, job.terminals[t]);
        if (!p.empty()) parts[p].push_back(t);
    }
    return parts;
}

std::optional<BridgePlanContext> build_bridge_plan_context(const World& world, const State& one, const State& two,
                                                           const std::string& part, const std::vector<std::size_t>& g1,
                                                           const std::vector<std::size_t>& g2,
                                                           const std::vector<std::size_t>& g1_all,
                                                           const std::vector<std::size_t>& g2_all) {
    BridgePlanContext ctx{world.board(), one, two, g1, g2, g1_all, g2_all, 0.0, 0.0, {}, 1.0, 0.0, 0.0, 1.0, 0, {}, {}, {}, {}, {}, {}, false, {}, std::numeric_limits<Nm>::min(), std::numeric_limits<Nm>::min(), std::numeric_limits<Nm>::min(), std::numeric_limits<Nm>::min(), std::numeric_limits<Nm>::max(), std::numeric_limits<Nm>::min(), 0, 0, 0, {}, {}};
    compute_bridge_centroid(one, two, g1_all, g2_all, ctx);
    bool has_partner = false;
    Point partner_pos{}, partner_neg{};
    compute_bridge_direction(ctx.board, one, two, part, ctx, has_partner, partner_pos, partner_neg);
    resolve_bridge_axes(ctx.board, part, has_partner, partner_pos, partner_neg, ctx);
    collect_exit_choices(world, ctx);
    if (ctx.exit_choices.empty()) return std::nullopt;
    init_corridor_and_bounds(ctx);
    measure_bridge_pads_and_layers(ctx);
    return ctx;
}

}
