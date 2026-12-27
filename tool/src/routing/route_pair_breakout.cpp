#include "route_pair_internal.hpp"

namespace schgen::route::pair_detail {
namespace {

enum class BreakoutFail { none, detour, hairpin, exit_fold, trunk_fold, copper };

bool has_cross_layer_hairpin(const World& world, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next,
                             std::size_t on, const Path& path) {
    if (pads.empty() || path.items.empty()) return false;
    const int net = world.item(pads.front()).net;
    const double cos_lim = pair_breakout_hairpin_cos.value;
    std::vector<Point> via_centres;
    const auto add_via_pt = [&](Point pt) {
        if (std::find(via_centres.begin(), via_centres.end(), pt) == via_centres.end()) via_centres.push_back(pt);
    };
    for (const Item& item : path.items) {
        if (item.kind == ItemKind::via) {
            add_via_pt(item.shape.core[0]);
        } else if (item.kind == ItemKind::track && item.shape.count >= 2) {
            for (const Point end_pt : {item.shape.core[0], item.shape.core[1]}) {
                const Item probe{ItemKind::track, net, item.first, item.first, disc(end_pt, 0), 0, {}, 0};
                world.each_meeting(probe, [&](std::size_t id) {
                    const Item& other = world.item(id);
                    if (other.kind == ItemKind::via && other.net == net && other.shape.core[0] == end_pt) add_via_pt(end_pt);
                });
            }
        }
    }
    for (const Point vc : via_centres) {
        std::vector<std::pair<std::size_t, std::pair<double, double>>> dirs;
        const auto add_seg = [&](std::size_t layer, Point a, Point b) {
            if (a != vc && b != vc) return;
            const Point other = a == vc ? b : a;
            const double len = length_of(vc, other);
            if (len <= 0.0) return;
            dirs.push_back({layer, {static_cast<double>(other.x - vc.x) / len, static_cast<double>(other.y - vc.y) / len}});
        };
        for (const Item& seg : path.items)
            if (seg.kind == ItemKind::track && seg.shape.count >= 2) add_seg(seg.first, seg.shape.core[0], seg.shape.core[1]);
        const std::size_t last_layer = world.board().rules.layers.empty() ? 0 : world.board().rules.layers.size() - 1;
        const Item probe{ItemKind::via, net, 0, last_layer, disc(vc, 0), 0, {}, 0};
        world.each_meeting(probe, [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.kind == ItemKind::track && other.net == net && other.shape.count >= 2)
                add_seg(other.first, other.shape.core[0], other.shape.core[1]);
        });
        if (vc == anchor && trunk_next != anchor) add_seg(on, anchor, trunk_next);
        for (std::size_t i = 0; i < dirs.size(); ++i)
            for (std::size_t j = i + 1; j < dirs.size(); ++j) {
                if (dirs[i].first == dirs[j].first) continue;
                const double dot = dirs[i].second.first * dirs[j].second.first + dirs[i].second.second * dirs[j].second.second;
                if (dot >= cos_lim) return true;
            }
    }
    return false;
}

BreakoutFail validate_breakout_path(const World& world, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next,
                                    std::size_t on, double breakout_cap, double max_detour_cap, const Path& path,
                                    std::string& reason, bool track_detour, BreakoutState& state) {
    if (path.length > breakout_cap) {
        if (track_detour) {
            if (path.length <= 2.0 * constants::breakout_reach.value) state.tight_exceeded = true;
            else if (path.length <= max_detour_cap) state.headroom_exceeded = true;
        }
        reason = world.item(pads.front()).owner + " (uncoupled breakout detour exceeds limit)";
        return BreakoutFail::detour;
    }
    if (has_cross_layer_hairpin(world, pads, anchor, trunk_next, on, path)) {
        reason = world.item(pads.front()).owner + " (breakout folds back across a via)";
        return BreakoutFail::hairpin;
    }
    for (auto it = path.items.begin(); it != path.items.end(); ++it) {
        if (it->kind == ItemKind::via) break;
        if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
        if (folds_back_on(world, it->shape.core[0], it->shape.core[1], it->first, pads)) {
            reason = world.item(pads.front()).owner + " (breakout folds back acutely onto its exit stub)";
            return BreakoutFail::exit_fold;
        }
        break;
    }
    for (auto it = path.items.rbegin(); it != path.items.rend(); ++it) {
        if (it->kind == ItemKind::via) break;
        if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
        const Point prev = it->shape.core[0], tip_pt = it->shape.core[1];
        const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
        const double bx = static_cast<double>(prev.x - tip_pt.x), by = static_cast<double>(prev.y - tip_pt.y);
        if (bx * tx + by * ty > 0) {
            reason = world.item(pads.front()).owner + " (breakout folds back acutely onto the coupled trunk)";
            return BreakoutFail::trunk_fold;
        }
        break;
    }
    for (const Item& item : path.items) {
        if (item.kind == ItemKind::track && crosses_split(world, item)) {
            reason = world.item(pads.front()).owner + " (track crosses a split in its reference plane)";
            return BreakoutFail::copper;
        }
        if (item.kind == ItemKind::via && !world.pours_admit(item)) {
            reason = world.item(pads.front()).owner + " (its via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," +
                     std::to_string(layout::to_mm(item.shape.core[0].y)) + " would leave a pour narrower than its current needs)";
            return BreakoutFail::copper;
        }
        if (const auto hit = world.conflict(item)) {
            reason = world.item(pads.front()).owner + " (its track would touch " +
                     (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner) + ")";
            return BreakoutFail::copper;
        }
    }
    return BreakoutFail::none;
}

bool commit_breakout_path(World& world, const Path& path, std::vector<std::size_t>& items, PairResult& result, BreakoutState& state) {
    for (const Item& item : path.items) items.push_back(world.add(item));
    result.loose_length += path.length;
    state.joined.push_back(path.length);
    return true;
}

void reverse_path_items(Path& path) {
    std::reverse(path.items.begin(), path.items.end());
    for (Item& item : path.items) {
        if (item.kind == ItemKind::track && item.shape.count >= 2)
            std::swap(item.shape.core[0], item.shape.core[1]);
    }
}

bool retry_trunk_fold_breakout(World& world, const SearchSetup& leg_setup, const SearchSetup& retry_setup,
                               int net, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next,
                               std::size_t on, Nm tail_half, double breakout_cap, double max_detour_cap,
                               std::vector<std::size_t>& items, PairResult& result, BreakoutState& state) {
    const Board& board = world.board();
    const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
    if (tx == 0.0 && ty == 0.0) return false;
    const std::size_t dir_count = compass_x.size();
    const std::size_t trunk_h = snap_compass(tx, ty);
    const std::size_t opp = (trunk_h + dir_count / 2) % dir_count;
    std::array<std::size_t, 5> dirs{opp, (opp + 1) % dir_count, (opp + dir_count - 1) % dir_count,
                                    (trunk_h + 2) % dir_count, (trunk_h + dir_count - 2) % dir_count};
    const Point pad_ref = centre_of(world.item(pads.front()));
    std::sort(dirs.begin(), dirs.end(), [&](std::size_t lhs, std::size_t rhs) {
        const Point pl{anchor.x + compass_x[lhs] * leg_setup.pitch, anchor.y + compass_y[lhs] * leg_setup.pitch};
        const Point pr{anchor.x + compass_x[rhs] * leg_setup.pitch, anchor.y + compass_y[rhs] * leg_setup.pitch};
        return length_of(pad_ref, pl) < length_of(pad_ref, pr);
    });
    const std::size_t lead_attempts = static_cast<std::size_t>(pair_breakout_lead_attempts.value);
    const std::size_t lead_step = static_cast<std::size_t>(pair_breakout_lead_step.value);
    for (std::size_t mult = 1; mult <= lead_attempts; ++mult) {
        const Nm step = static_cast<Nm>(mult * lead_step) * leg_setup.pitch;
        for (const std::size_t dir : dirs) {
            const Point lead_pt{anchor.x + compass_x[dir] * step, anchor.y + compass_y[dir] * step};
            const Item tail{ItemKind::track, net, on, on, capsule(lead_pt, anchor, tail_half), 0, {}, 0};
            if (!within(tail.shape, board.outline, board.rules.edge_clearance) || crosses_split(world, tail) || !world.clear_of(tail))
                continue;
            const auto try_commit = [&](Path cand) -> bool {
                cand.items.push_back(tail);
                cand.length += length_of(lead_pt, anchor);
                std::string retry_why;
                if (validate_breakout_path(world, pads, anchor, trunk_next, on, breakout_cap, max_detour_cap, cand, retry_why, false, state) == BreakoutFail::none)
                    return commit_breakout_path(world, cand, items, result, state);
                return false;
            };
            SearchResult retry = find_path_to(world, retry_setup, net, pads, lead_pt, on);
            state.total_opened += retry.opened;
            result.opened = state.total_opened;
            if (retry.path && !retry.path->items.empty()) {
                const Item& last_it = retry.path->items.back();
                bool end_ok = false;
                if (last_it.kind == ItemKind::track) {
                    end_ok = last_it.shape.count >= 2 && last_it.shape.core[1] == lead_pt &&
                             last_it.shape.core[0] != last_it.shape.core[1] && dot128(lead_pt, last_it.shape.core[0], anchor) <= 0;
                } else if (last_it.kind == ItemKind::via) {
                    end_ok = last_it.shape.core[0] == lead_pt;
                }
                if (end_ok && try_commit(std::move(*retry.path))) return true;
            }
            if (retry_setup.surface) {
                const std::size_t rev_mark = world.mark();
                const std::size_t tail_id = world.add(Item{ItemKind::track, net, on, on, capsule(anchor, lead_pt, tail_half), 0, {}, 0});
                SearchResult rev = find_path(world, retry_setup, net, {tail_id}, pads);
                world.rollback(rev_mark);
                state.total_opened += rev.opened;
                result.opened = state.total_opened;
                if (rev.path && !rev.path->items.empty()) {
                    reverse_path_items(*rev.path);
                    const Item& last_it = rev.path->items.back();
                    bool end_ok = false;
                    if (last_it.kind == ItemKind::track) {
                        end_ok = last_it.shape.count >= 2 && last_it.shape.core[1] == lead_pt &&
                                 last_it.shape.core[0] != last_it.shape.core[1] && dot128(lead_pt, last_it.shape.core[0], anchor) <= 0;
                    } else if (last_it.kind == ItemKind::via) {
                        end_ok = last_it.shape.core[0] == lead_pt;
                    }
                    if (end_ok && try_commit(std::move(*rev.path))) return true;
                }
            }
        }
    }
    return false;
}

bool exit_fold_start_ok(const Path& retry_path, const Item& head, Point s0, Point lead_start, std::size_t s_layer) {
    const Item& first_it = retry_path.items.front();
    if (first_it.kind == ItemKind::track) {
        return first_it.shape.count >= 2 && first_it.shape.core[0] == lead_start &&
               first_it.shape.core[0] != first_it.shape.core[1] && dot128(lead_start, s0, first_it.shape.core[1]) <= 0;
    }
    if (first_it.kind == ItemKind::via && touching(head.shape, first_it.shape)) {
        if (first_it.shape.core[0] == lead_start) return true;
        for (std::size_t n = 1; n < retry_path.items.size(); ++n) {
            const Item& nxt = retry_path.items[n];
            if (nxt.kind == ItemKind::via) break;
            if (nxt.kind == ItemKind::track && nxt.shape.count >= 2 && nxt.shape.core[0] != nxt.shape.core[1]) {
                const Point vc = first_it.shape.core[0];
                const Point out_to = nxt.shape.core[0] == vc ? nxt.shape.core[1] : nxt.shape.core[0];
                const double la = length_of(s0, lead_start), lb = length_of(vc, out_to);
                if (la > 0.0 && lb > 0.0 && nxt.first != s_layer) {
                    const double fold_cos = (static_cast<double>(s0.x - lead_start.x) * static_cast<double>(out_to.x - vc.x) +
                                             static_cast<double>(s0.y - lead_start.y) * static_cast<double>(out_to.y - vc.y)) /
                                            (la * lb);
                    if (fold_cos > pair_breakout_hairpin_cos.value) return false;
                }
                break;
            }
        }
        return true;
    }
    return false;
}

bool find_exit_fold_stub(const World& world, const std::vector<std::size_t>& pads, std::size_t on,
                        const Path& found_path, Point& s0, std::size_t& s_layer,
                        std::optional<Point>& stub_other, Nm& stub_half) {
    s_layer = on;
    for (const Item& seg : found_path.items) {
        if (seg.kind == ItemKind::via) break;
        if (seg.kind != ItemKind::track || seg.shape.count < 2 || seg.shape.core[0] == seg.shape.core[1]) continue;
        s0 = seg.shape.core[0];
        s_layer = seg.first;
        const __int128 seg_dx = static_cast<__int128>(seg.shape.core[1].x) - s0.x;
        const __int128 seg_dy = static_cast<__int128>(seg.shape.core[1].y) - s0.y;
        for (const std::size_t pid : pads) {
            const Item& stub = world.item(pid);
            if (stub.kind != ItemKind::track || stub.first != s_layer || stub.shape.count < 2) continue;
            const Point a = stub.shape.core[0], b = stub.shape.core[1];
            if (a == b || (s0 != a && s0 != b)) continue;
            const Point other = s0 == a ? b : a;
            if (seg_dx * (static_cast<__int128>(s0.x) - other.x) + seg_dy * (static_cast<__int128>(s0.y) - other.y) < 0) {
                stub_other = other;
                stub_half = stub.shape.radius;
                break;
            }
        }
        break;
    }
    return stub_other.has_value();
}

bool retry_exit_fold_breakout(World& world, const SearchSetup& leg_setup, const SearchSetup& retry_setup,
                              int net, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next,
                              std::size_t on, Nm tail_half, double breakout_cap, double max_detour_cap,
                              const Path& found_path, std::vector<std::size_t>& items, PairResult& result, BreakoutState& state) {
    const Board& board = world.board();
    Point s0{};
    std::size_t s_layer = on;
    std::optional<Point> stub_other;
    Nm stub_half = 0;
    if (!find_exit_fold_stub(world, pads, on, found_path, s0, s_layer, stub_other, stub_half)) return false;
    const std::size_t dir_count = compass_x.size();
    const std::size_t out_h = snap_compass(static_cast<double>(s0.x - stub_other->x), static_cast<double>(s0.y - stub_other->y));
    std::array<std::size_t, 5> dirs{out_h, (out_h + 1) % dir_count, (out_h + dir_count - 1) % dir_count,
                                    (out_h + 2) % dir_count, (out_h + dir_count - 2) % dir_count};
    std::sort(dirs.begin(), dirs.end(), [&](std::size_t lhs, std::size_t rhs) {
        const Point pl{s0.x + compass_x[lhs] * leg_setup.pitch, s0.y + compass_y[lhs] * leg_setup.pitch};
        const Point pr{s0.x + compass_x[rhs] * leg_setup.pitch, s0.y + compass_y[rhs] * leg_setup.pitch};
        return length_of(anchor, pl) < length_of(anchor, pr);
    });
    const Nm head_half = stub_half > 0 ? stub_half : tail_half;
    const std::size_t lead_attempts = static_cast<std::size_t>(pair_breakout_lead_attempts.value);
    const std::size_t lead_step = static_cast<std::size_t>(pair_breakout_lead_step.value);
    for (std::size_t mult = 1; mult <= lead_attempts; ++mult) {
        const Nm step = static_cast<Nm>(mult * lead_step) * leg_setup.pitch;
        for (const std::size_t dir : dirs) {
            const Point lead_start{s0.x + compass_x[dir] * step, s0.y + compass_y[dir] * step};
            const Item head{ItemKind::track, net, s_layer, s_layer, capsule(s0, lead_start, head_half), 0, {}, 0};
            if (!within(head.shape, board.outline, board.rules.edge_clearance) || crosses_split(world, head) || !world.clear_of(head))
                continue;
            const std::size_t head_mark = world.mark();
            world.add(head);
            const std::size_t tip_seed = world.add(Item{ItemKind::track, net, s_layer, s_layer, disc(lead_start, head_half), 0, {}, 0});
            SearchResult retry = find_path_to(world, retry_setup, net, {tip_seed}, anchor, on);
            world.rollback(head_mark);
            state.total_opened += retry.opened;
            result.opened = state.total_opened;
            if (!retry.path || retry.path->items.empty()) continue;
            if (!exit_fold_start_ok(*retry.path, head, s0, lead_start, s_layer)) continue;
            Path combined;
            combined.items.reserve(1 + retry.path->items.size());
            combined.items.push_back(head);
            combined.items.insert(combined.items.end(), retry.path->items.begin(), retry.path->items.end());
            combined.length = length_of(s0, lead_start) + retry.path->length;
            std::string retry_why;
            if (validate_breakout_path(world, pads, anchor, trunk_next, on, breakout_cap, max_detour_cap, combined, retry_why, false, state) == BreakoutFail::none)
                return commit_breakout_path(world, combined, items, result, state);
        }
    }
    return false;
}

SearchResult find_breakout_candidate(const World& world, const SearchSetup& base, int net, const std::vector<std::size_t>& pads,
                                     Point anchor, std::size_t on, bool touches_on, bool allow_via_fallback,
                                     SearchSetup& used_setup, PairResult& result, BreakoutState& state) {
    const auto run = [&](const SearchSetup& attempt_setup) {
        SearchResult res = find_path_to(world, attempt_setup, net, pads, anchor, on);
        state.total_opened += res.opened;
        result.opened = state.total_opened;
        return res;
    };
    used_setup = base;
    if (touches_on) {
        SearchSetup flat_setup = base;
        flat_setup.surface = true;
        used_setup = flat_setup;
        SearchResult found = run(flat_setup);
        if (found.path) return found;
        if (!found.exhausted && !flat_setup.narrowest) {
            flat_setup.narrowest = true;
            used_setup = flat_setup;
            found = run(flat_setup);
            if (found.path) return found;
        }
        if (!allow_via_fallback) return found;
        SearchSetup via_setup = base;
        via_setup.surface = false;
        via_setup.narrowest = true;
        used_setup = via_setup;
        return run(via_setup);
    }
    if (allow_via_fallback && !base.narrowest) {
        SearchSetup narrow_setup = base;
        narrow_setup.narrowest = true;
        used_setup = narrow_setup;
        return run(narrow_setup);
    }
    return run(base);
}

bool pads_touch_layer(const World& world, const std::vector<std::size_t>& pads, std::size_t on) {
    return std::any_of(pads.begin(), pads.end(), [&](const std::size_t pid) {
        const Item& pad = world.item(pid);
        return pad.first <= on && on <= pad.last;
    });
}

bool join_single_breakout(World& world, const SearchSetup& own, int net, const std::vector<std::size_t>& pads,
                          Point anchor, Point trunk_next, std::size_t on, double breakout_cap, double max_detour_cap,
                          bool allow_via_fallback, std::vector<std::size_t>& items, PairResult& result, BreakoutState& state) {
    const Board& board = world.board();
    const double away = length_of(centre_of(world.item(pads.front())), anchor);
    const std::size_t scaled_budget = std::max(static_cast<std::size_t>(pair_breakout_budget_floor.value),
                                               static_cast<std::size_t>(std::llround(static_cast<double>(own.budget) * away / pair_breakout_budget_span.value)));
    SearchSetup leg_setup = own;
    leg_setup.budget = std::min(own.budget, scaled_budget);
    const bool touches_on = std::any_of(pads.begin(), pads.end(), [&](const std::size_t pid) {
        const Item& pad = world.item(pid);
        return pad.first <= on && on <= pad.last;
    });
    const bool same_layer_pads = !pads.empty() && std::all_of(pads.begin(), pads.end(), [&](const std::size_t pid) {
        const Item& pad = world.item(pid);
        return pad.first <= on && on <= pad.last && pad.first == pad.last;
    });
    if (same_layer_pads)
        leg_setup.via = static_cast<Nm>(std::llround(static_cast<double>(leg_setup.via) * pair_breakout_same_layer_via_mult.value));
    SearchSetup used_setup = leg_setup;
    SearchResult found = find_breakout_candidate(world, leg_setup, net, pads, anchor, on, touches_on, allow_via_fallback && !own.surface, used_setup, result, state);
    if (!found.path) {
        state.stuck = world.item(pads.front()).owner + (found.exhausted ? " (search budget spent)" : " (walled in)") + " to " +
                      std::to_string(layout::to_mm(anchor.x)) + "," + std::to_string(layout::to_mm(anchor.y)) + " on " + board.rules.layers[on].name;
        return false;
    }
    BreakoutFail primary_fail = validate_breakout_path(world, pads, anchor, trunk_next, on, breakout_cap, max_detour_cap, *found.path, state.stuck, true, state);
    if (primary_fail == BreakoutFail::detour && used_setup.surface && touches_on && allow_via_fallback && !own.surface) {
        SearchSetup via_setup = leg_setup;
        via_setup.surface = false;
        via_setup.narrowest = true;
        SearchResult via_found = find_path_to(world, via_setup, net, pads, anchor, on);
        state.total_opened += via_found.opened;
        result.opened = state.total_opened;
        if (via_found.path) {
            std::string via_why;
            const BreakoutFail via_fail = validate_breakout_path(world, pads, anchor, trunk_next, on, breakout_cap, max_detour_cap, *via_found.path, via_why, false, state);
            if (via_fail == BreakoutFail::none) return commit_breakout_path(world, *via_found.path, items, result, state);
        }
    }
    if (primary_fail == BreakoutFail::none) return commit_breakout_path(world, *found.path, items, result, state);
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& net_cls = board.rules.classes[net_entry.net_class];
    const Nm base_w = net_cls.pair_width > 0 ? net_cls.pair_width : net_cls.track;
    const Nm tail_half = (std::max({board.rules.least_track, base_w, net_entry.min_track, used_setup.min_track}) + 1) / 2;
    SearchSetup retry_setup = used_setup;
    retry_setup.budget = std::min(used_setup.budget, static_cast<std::size_t>(pair_breakout_retry_budget.value));
    retry_setup.greed = std::max(retry_setup.greed, unguided_spine_greed.value);
    retry_setup.margin = std::min(retry_setup.margin, static_cast<Nm>(constants::breakout_reach.value));
    retry_setup.margin_rounds = 1;
    if (primary_fail == BreakoutFail::trunk_fold)
        return retry_trunk_fold_breakout(world, used_setup, retry_setup, net, pads, anchor, trunk_next, on, tail_half, breakout_cap, max_detour_cap, items, result, state);
    if (primary_fail == BreakoutFail::exit_fold)
        return retry_exit_fold_breakout(world, used_setup, retry_setup, net, pads, anchor, trunk_next, on, tail_half, breakout_cap, max_detour_cap, *found.path, items, result, state);
    return false;
}

struct EndTrial {
    bool ok = false;
    bool tight_exceeded = false;
    bool headroom_exceeded = false;
    int first_vias = 0, second_vias = 0;
    double first_len = 0, second_len = 0;
    std::vector<Item> first_copper, second_copper;
    std::string why;
};

EndTrial run_end_trial(World& world, const SearchSetup& own, int first, int second,
                       const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                       const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next,
                       std::size_t on, double breakout_cap, double max_detour_cap, bool swap, bool allow_via_fallback,
                       PairResult& result, BreakoutState& state) {
    EndTrial trial;
    const std::size_t end_mark = world.mark();
    const double prev_loose = result.loose_length;
    const std::size_t prev_first = result.first_items.size(), prev_second = result.second_items.size();
    const std::size_t prev_joined = state.joined.size();
    state.stuck.clear();
    state.tight_exceeded = false;
    state.headroom_exceeded = false;
    bool ok = false;
    if (!swap) {
        ok = join_single_breakout(world, own, first, first_pads, first_anchor, first_trunk_next, on, breakout_cap, max_detour_cap, allow_via_fallback, result.first_items, result, state) &&
             join_single_breakout(world, own, second, second_pads, second_anchor, second_trunk_next, on, breakout_cap, max_detour_cap, allow_via_fallback, result.second_items, result, state);
        if (ok) {
            trial.first_len = state.joined[prev_joined];
            trial.second_len = state.joined[prev_joined + 1];
        }
    } else {
        ok = join_single_breakout(world, own, second, second_pads, second_anchor, second_trunk_next, on, breakout_cap, max_detour_cap, allow_via_fallback, result.second_items, result, state) &&
             join_single_breakout(world, own, first, first_pads, first_anchor, first_trunk_next, on, breakout_cap, max_detour_cap, allow_via_fallback, result.first_items, result, state);
        if (ok) {
            trial.second_len = state.joined[prev_joined];
            trial.first_len = state.joined[prev_joined + 1];
        }
    }
    trial.ok = ok;
    trial.tight_exceeded = state.tight_exceeded;
    trial.headroom_exceeded = state.headroom_exceeded;
    trial.why = state.stuck;
    if (ok) {
        for (std::size_t i = prev_first; i < result.first_items.size(); ++i) {
            const Item& item = world.item(result.first_items[i]);
            if (item.kind == ItemKind::via) ++trial.first_vias;
            trial.first_copper.push_back(item);
        }
        for (std::size_t i = prev_second; i < result.second_items.size(); ++i) {
            const Item& item = world.item(result.second_items[i]);
            if (item.kind == ItemKind::via) ++trial.second_vias;
            trial.second_copper.push_back(item);
        }
    }
    world.rollback(end_mark);
    result.loose_length = prev_loose;
    result.first_items.resize(prev_first);
    result.second_items.resize(prev_second);
    state.joined.resize(prev_joined);
    return trial;
}

const EndTrial* pick_best_trial(const EndTrial& direct, const EndTrial& swapped) {
    if (direct.ok && swapped.ok) {
        const bool direct_sym = direct.first_vias == direct.second_vias;
        const bool swapped_sym = swapped.first_vias == swapped.second_vias;
        if (direct_sym != swapped_sym) return swapped_sym ? &swapped : &direct;
        const int direct_asym = std::abs(direct.first_vias - direct.second_vias);
        const int swapped_asym = std::abs(swapped.first_vias - swapped.second_vias);
        const int direct_vias = direct.first_vias + direct.second_vias;
        const int swapped_vias = swapped.first_vias + swapped.second_vias;
        if (swapped_asym != direct_asym) return swapped_asym < direct_asym ? &swapped : &direct;
        if (swapped_vias != direct_vias) return swapped_vias < direct_vias ? &swapped : &direct;
        return std::abs(swapped.first_len - swapped.second_len) < std::abs(direct.first_len - direct.second_len) ? &swapped : &direct;
    }
    if (direct.ok) return &direct;
    if (swapped.ok) return &swapped;
    return nullptr;
}

}

bool join_pair_end(World& world, const SearchSetup& own, int first, int second,
                   const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                   const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next,
                   std::size_t on, bool is_near, Nm skew_most, double prior_skew, double near_stub_diff,
                   double end_skew_tol, double breakout_cap, double max_detour_cap, bool allow_asym_vias,
                   PairResult& result, BreakoutState& state, bool& out_tight, bool& out_headroom) {
    const auto run_pair_orders = [&](bool allow_via, EndTrial& out_direct, EndTrial& out_swapped) {
        out_direct = run_end_trial(world, own, first, second, first_pads, first_anchor, first_trunk_next,
                                   second_pads, second_anchor, second_trunk_next, on, breakout_cap, max_detour_cap, false, allow_via, result, state);
        const bool near_phase_ok = !is_near || skew_most <= 0 ||
                                   std::abs(prior_skew + near_stub_diff + (out_direct.first_len - out_direct.second_len)) <= static_cast<double>(skew_most);
        const bool direct_clean = out_direct.ok && out_direct.first_vias == out_direct.second_vias &&
                                  std::abs(out_direct.first_len - out_direct.second_len) <= end_skew_tol && near_phase_ok;
        out_swapped = direct_clean ? EndTrial{}
                                   : run_end_trial(world, own, first, second, first_pads, first_anchor, first_trunk_next,
                                                   second_pads, second_anchor, second_trunk_next, on, breakout_cap, max_detour_cap, true, allow_via, result, state);
        return pick_best_trial(out_direct, out_swapped);
    };
    EndTrial direct, swapped;
    const EndTrial* pick = run_pair_orders(false, direct, swapped);
    EndTrial via_direct, via_swapped;
    const bool need_fallback = !pick || pick->first_vias != pick->second_vias;
    const bool can_fallback = !own.surface && (pads_touch_layer(world, first_pads, on) || pads_touch_layer(world, second_pads, on) || !own.narrowest);
    if (need_fallback && can_fallback) {
        const EndTrial* via_pick = run_pair_orders(true, via_direct, via_swapped);
        if (via_pick) pick = pick ? pick_best_trial(*pick, *via_pick) : via_pick;
    }
    if (!pick) {
        state.stuck = !direct.why.empty() ? direct.why : (!swapped.why.empty() ? swapped.why : via_direct.why);
        out_tight = direct.tight_exceeded || swapped.tight_exceeded || via_direct.tight_exceeded || via_swapped.tight_exceeded;
        out_headroom = direct.headroom_exceeded || swapped.headroom_exceeded || via_direct.headroom_exceeded || via_swapped.headroom_exceeded;
        return false;
    }
    if (!allow_asym_vias && pick->first_vias != pick->second_vias) {
        state.stuck = world.item(first_pads.front()).owner + " (asymmetric breakout vias)";
        out_tight = direct.tight_exceeded || swapped.tight_exceeded;
        out_headroom = direct.headroom_exceeded || swapped.headroom_exceeded;
        return false;
    }
    out_tight = false;
    out_headroom = false;
    for (const Item& item : pick->first_copper) result.first_items.push_back(world.add(item));
    for (const Item& item : pick->second_copper) result.second_items.push_back(world.add(item));
    result.loose_length += pick->first_len + pick->second_len;
    state.joined.push_back(pick->first_len);
    state.joined.push_back(pick->second_len);
    return true;
}

}
