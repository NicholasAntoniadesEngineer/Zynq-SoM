#include "route_power_sweep_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace schgen::route::power_sweep_detail {
namespace {

std::size_t distinct_pad_owners(const Board& base_board, const std::string& net_name) {
    const int target = find_net_index(base_board, net_name);
    if (target == no_net) return 0;
    std::set<std::string> owners;
    for (const Item& item : base_board.fixed)
        if (item.kind == ItemKind::pad && item.net == target && base_board.taps.count(item.owner) == 0) owners.insert(item.owner);
    return owners.size();
}

std::vector<Box> anchors_for_shut(const Board& base_board, const ShutPad& shut, const std::vector<Item>& witness) {
    const int target = find_net_index(base_board, shut.net);
    std::optional<Box> anchor;
    for (const Item& item : base_board.fixed) {
        if (item.kind != ItemKind::pad || item.owner != shut.pin) continue;
        if (target != no_net && item.net != target) continue;
        const Box bound = item.shape.bound();
        anchor = anchor ? layout::united(*anchor, bound) : bound;
    }
    std::vector<Box> anchors;
    if (anchor) anchors.push_back(*anchor);
    if (shut.apart && target != no_net && !witness.empty()) {
        std::vector<Box> touched;
        std::optional<Box> nearest_box;
        double nearest_dist = std::numeric_limits<double>::max();
        const auto center_of = [](const Box& b) -> Point { return {(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2}; };
        const Point tail = center_of(witness.back().shape.bound());
        for (const Item& item : base_board.fixed) {
            if (item.kind != ItemKind::pad || item.net != target || item.owner == shut.pin || base_board.taps.count(item.owner) != 0) continue;
            const Box bound = item.shape.bound();
            const bool touches_witness = std::any_of(witness.begin(), witness.end(), [&](const Item& w) {
                return item.first <= w.last && w.first <= item.last && touching(item.shape, w.shape);
            });
            if (touches_witness) {
                touched.push_back(bound);
            } else if (touched.empty()) {
                const double dist = length_of(center_of(bound), tail);
                if (dist < nearest_dist) {
                    nearest_dist = dist;
                    nearest_box = bound;
                }
            }
        }
        if (!touched.empty()) anchors.insert(anchors.end(), touched.begin(), touched.end());
        else if (nearest_box) anchors.push_back(*nearest_box);
    }
    if (anchors.empty() && !witness.empty()) anchors.push_back(witness.front().shape.bound());
    return anchors;
}

std::vector<Item> local_corridor(const std::vector<Item>& group, const std::vector<Box>& anchors) {
    const Nm reach = static_cast<Nm>(constants::keep_reach.value);
    std::vector<Item> kept;
    for (const Item& item : group) {
        const Box ib = item.shape.bound();
        const bool near = std::any_of(anchors.begin(), anchors.end(), [&](const Box& anchor) {
            return layout::overlaps(ib, layout::grown(anchor, reach));
        });
        if (near) kept.push_back(item);
    }
    if (kept.empty() && !group.empty()) kept.push_back(group.front());
    return kept;
}

bool point_in_box(Point p, const Box& box) {
    return p.x >= box.x0 && p.x <= box.x1 && p.y >= box.y0 && p.y <= box.y1;
}

std::optional<Item> try_clip_exit_track(const Item& item, const Box& reach_box, Point pad_center, double reach_d) {
    if (item.shape.count < 2) {
        if (point_in_box(item.shape.core[0], reach_box)) return item;
        return std::nullopt;
    }
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
    const double d0 = length_of(p0, pad_center), d1 = length_of(p1, pad_center);
    const bool zero_first = d0 <= d1;
    const Point near_pt = zero_first ? p0 : p1, far_pt = zero_first ? p1 : p0;
    if (!point_in_box(mid, reach_box) && !point_in_box(near_pt, reach_box)) return std::nullopt;
    const double near_d = zero_first ? d0 : d1, far_d = zero_first ? d1 : d0;
    if (point_in_box(near_pt, reach_box) && near_d < reach_d && far_d > reach_d) {
        const double dx = static_cast<double>(far_pt.x - near_pt.x);
        const double dy = static_cast<double>(far_pt.y - near_pt.y);
        const double ax = static_cast<double>(near_pt.x - pad_center.x);
        const double ay = static_cast<double>(near_pt.y - pad_center.y);
        const double a = dx * dx + dy * dy;
        const double b = 2.0 * (ax * dx + ay * dy);
        const double c = ax * ax + ay * ay - reach_d * reach_d;
        const double disc = b * b - 4.0 * a * c;
        if (a > 0.0 && disc >= 0.0) {
            const double t = (-b + std::sqrt(disc)) / (2.0 * a);
            if (t > 0.0 && t < 1.0) {
                const Point clipped_far{near_pt.x + static_cast<Nm>(std::llround(t * dx)),
                                        near_pt.y + static_cast<Nm>(std::llround(t * dy))};
                if (clipped_far != near_pt) {
                    Item clipped = item;
                    clipped.shape = zero_first
                        ? capsule(p0, clipped_far, item.shape.radius)
                        : capsule(clipped_far, p1, item.shape.radius);
                    return clipped;
                }
            }
        }
    }
    return item;
}

std::vector<Item> exit_prefix(const std::vector<Item>& group, const Box& pad_box, Nm prefix_reach, Nm prefix_via_reach) {
    if (group.empty()) return {};
    const Box seed_box = layout::grown(pad_box, static_cast<Nm>(constants::stub_step.value));
    const Box reach_box = layout::grown(pad_box, prefix_reach);
    const Box via_box = layout::grown(pad_box, prefix_via_reach);
    const Shape pad_rect = rectangle(pad_box);
    const Point pad_center{(pad_box.x0 + pad_box.x1) / 2, (pad_box.y0 + pad_box.y1) / 2};
    const double reach_d = static_cast<double>(prefix_reach);
    std::vector<char> visited(group.size(), 0);
    std::vector<std::size_t> queue;
    std::vector<Item> kept;
    const auto accept = [&](std::size_t idx) {
        const Item& item = group[idx];
        if (item.kind == ItemKind::via) {
            if (layout::overlaps(item.shape.bound(), via_box)) {
                visited[idx] = 1;
                kept.push_back(item);
            }
            return;
        }
        if (const std::optional<Item> kept_item = try_clip_exit_track(item, reach_box, pad_center, reach_d)) {
            visited[idx] = 1;
            kept.push_back(*kept_item);
            queue.push_back(idx);
        }
    };
    for (std::size_t idx = 0; idx < group.size(); ++idx)
        if (touching(group[idx].shape, pad_rect) || layout::overlaps(group[idx].shape.bound(), seed_box)) accept(idx);
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const Item& cur = group[queue[head]];
        for (std::size_t next = 0; next < group.size(); ++next) {
            if (visited[next]) continue;
            const Item& cand = group[next];
            if (cur.first <= cand.last && cand.first <= cur.last && touching(cur.shape, cand.shape)) accept(next);
        }
    }
    return kept;
}

bool is_sense_only_shut(const ShutPad& shut) {
    if (shut.blockers.empty()) return false;
    bool has_sense = false;
    for (const std::string& blocker : shut.blockers) {
        if (blocker.find(planned_track) != std::string::npos) return false;
        if (blocker.find(planned_sense) != std::string::npos) has_sense = true;
    }
    return has_sense;
}

bool same_witness_items(const std::vector<Item>& a, const std::vector<Item>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].net != b[i].net || a[i].first != b[i].first ||
            a[i].last != b[i].last || a[i].shape.count != b[i].shape.count ||
            a[i].shape.radius != b[i].shape.radius)
            return false;
        for (std::size_t c = 0; c < a[i].shape.count; ++c)
            if (a[i].shape.core[c] != b[i].shape.core[c]) return false;
    }
    return true;
}

struct WitnessGroup {
    std::string net;
    std::string pin;
    std::vector<Item> items;
    std::vector<Item> full_items;
    std::vector<Box> anchors;
    bool apart = false;
    bool sense_only = false;
};

bool any_shut_still_blocked_after_stubs(const std::string& board_text, const JsonNode& project,
                                        const RunSetup& setup, const RunSetup& stub_setup,
                                        const std::vector<ShutPad>& shut) {
    if (shut.empty()) return false;
    const Board retry_board = loaded_board(board_text, project, setup);
    World retry_world(retry_board);
    route_all(retry_world, stub_setup);
    for (const ShutPad& pad : shut) {
        if (shut_corridor_witness(retry_board, retry_world, setup, pad).empty()) return true;
    }
    return false;
}

bool escalate_witness_group(WitnessGroup& group, bool direct_to_full) {
    if (group.full_items.empty()) return false;
    if (!direct_to_full) {
        std::vector<Item> corridor = local_corridor(group.full_items, group.anchors);
        if (!corridor.empty() && !same_witness_items(corridor, group.items) && !same_witness_items(corridor, group.full_items)) {
            group.items = std::move(corridor);
            return true;
        }
    }
    group.items = std::move(group.full_items);
    group.full_items.clear();
    return true;
}

bool is_group_shut(const WitnessGroup& group, const std::vector<ShutPad>& shut) {
    return std::any_of(shut.begin(), shut.end(), [&](const ShutPad& pad) {
        return pad.net == group.net && pad.pin == group.pin;
    });
}

std::vector<Item> trim_witness_group(const WitnessGroup& group, Nm non_apart_reach) {
    const Nm via_reach = static_cast<Nm>(constants::witness_exit_via_reach.value);
    if (!group.apart && !group.items.empty()) {
        const Box pad_box = !group.anchors.empty() ? group.anchors.front() : group.items.front().shape.bound();
        std::vector<Item> kept = exit_prefix(group.items, pad_box, non_apart_reach, via_reach);
        if (!kept.empty()) return kept;
    }
    return local_corridor(group.items, group.anchors);
}

struct WitnessState {
    Board base_board;
    RunSetup stub_setup;
    std::vector<Item> base_held;
    std::optional<World> witness_world;
    std::vector<Item> held_rail_corridors;
    std::vector<Item> held_sense_corridors;
    std::vector<WitnessGroup> witness_groups;
    std::set<std::string> held_full_nets;
    std::set<std::pair<std::string, std::string>> held_pins;
    bool tried_bare_fallback = false;

    void reset_world(const std::vector<Item>& rail_items, const std::vector<Item>& sense_items) {
        witness_world.emplace(base_board);
        route_all(*witness_world, stub_setup);
        for (const Item& item : rail_items)
            if (!witness_world->conflict(item)) witness_world->add(item);
        for (const Item& item : sense_items)
            if (!witness_world->conflict(item)) witness_world->add(item);
    }

    void rebuild_held() {
        held_rail_corridors = base_held;
        held_sense_corridors.clear();
        for (const WitnessGroup& group : witness_groups) {
            std::vector<Item>& dst = group.sense_only ? held_sense_corridors : held_rail_corridors;
            dst.insert(dst.end(), group.items.begin(), group.items.end());
        }
        reset_world(held_rail_corridors, held_sense_corridors);
    }
};

std::size_t collect_round_witnesses(SweepContext& ctx, std::size_t sweep_index, std::size_t round,
                                    const Readiness& cur_ready, const SeedRun& run, WitnessState& ws) {
    const Nm exit_reach = static_cast<Nm>(constants::witness_exit_reach.value);
    const Nm via_reach = static_cast<Nm>(constants::witness_exit_via_reach.value);
    std::map<std::string, std::size_t> shut_per_net;
    for (const ShutPad& shut : cur_ready.shut) ++shut_per_net[shut.net];
    std::size_t added_count = 0;
    for (const ShutPad& shut : cur_ready.shut) {
        if (ws.held_pins.count({shut.net, shut.pin}) != 0) continue;
        const bool two_pin_net = distinct_pad_owners(ws.base_board, shut.net) <= 2;
        if (ws.base_board.taps.count(shut.pin) == 0 && ws.held_full_nets.count(shut.net) != 0 && two_pin_net) continue;
        const std::vector<Item>* prefer_avoid = shut.apart && !run.tracks.copper.empty() ? &run.tracks.copper : nullptr;
        std::vector<Item> witness = shut_corridor_witness(ws.base_board, *ws.witness_world, ctx.setup, shut, prefer_avoid);
        if (witness.empty()) continue;
        const std::vector<Box> anchors = anchors_for_shut(ws.base_board, shut, witness);
        const std::vector<Item> full_witness = witness;
        const bool hold_both_ends = !shut.apart && two_pin_net && shut_per_net[shut.net] >= 2;
        std::vector<Item> compact;
        if (!shut.apart && !hold_both_ends) {
            const Box pad_box = !anchors.empty() ? anchors.front() : witness.front().shape.bound();
            compact = exit_prefix(witness, pad_box, exit_reach, via_reach);
        }
        if (compact.empty()) compact = local_corridor(witness, anchors);
        if (!compact.empty()) witness = std::move(compact);
        const bool covers_full = same_witness_items(witness, full_witness);
        const std::size_t mark = ws.witness_world->mark();
        bool witness_ok = true;
        for (const Item& item : witness) {
            if (ws.witness_world->conflict(item)) {
                witness_ok = false;
                break;
            }
            ws.witness_world->add(item);
        }
        if (!witness_ok) {
            ws.witness_world->rollback(mark);
            continue;
        }
        const bool sense_only = is_sense_only_shut(shut);
        ws.held_pins.insert({shut.net, shut.pin});
        if (covers_full) ws.held_full_nets.insert(shut.net);
        std::vector<Item>& dst = sense_only ? ws.held_sense_corridors : ws.held_rail_corridors;
        dst.insert(dst.end(), witness.begin(), witness.end());
        std::vector<Item> backup_full = covers_full ? std::vector<Item>{} : full_witness;
        ws.witness_groups.push_back({shut.net, shut.pin, std::move(witness), std::move(backup_full), anchors, shut.apart, sense_only});
        ++added_count;
    }
    std::ostringstream line;
    line << "[pour_rails] sweep " << sweep_index << " seed " << run.trial.seed << " retry round " << (round + 1)
         << ": added=" << added_count << " groups=" << ws.witness_groups.size()
         << " rail_items=" << ws.held_rail_corridors.size() << " sense_items=" << ws.held_sense_corridors.size();
    sweep_log(ctx, line.str());
    return added_count;
}

bool trim_witnesses_for_refused(const Board& base_board, int refused_net, WitnessState& ws) {
    const Nm reach = static_cast<Nm>(constants::keep_reach.value);
    const Nm tight_reach = static_cast<Nm>(constants::witness_exit_tight_reach.value);
    std::vector<Box> refused_boxes;
    for (const Item& item : base_board.fixed)
        if (item.kind == ItemKind::pad && item.net == refused_net)
            refused_boxes.push_back(layout::grown(item.shape.bound(), reach));
    const auto overlaps_refused = [&](const std::vector<Item>& items) {
        for (const Item& item : items) {
            const Box ib = item.shape.bound();
            for (const Box& rb : refused_boxes)
                if (layout::overlaps(ib, rb)) return true;
        }
        return false;
    };
    std::vector<WitnessGroup> trimmed_groups;
    bool changed = false;
    for (const WitnessGroup& group : ws.witness_groups) {
        if (overlaps_refused(group.items)) {
            changed = true;
            std::vector<Item> kept = trim_witness_group(group, tight_reach);
            if (!kept.empty() && !overlaps_refused(kept))
                trimmed_groups.push_back({group.net, group.pin, std::move(kept), {}, group.anchors, group.apart, group.sense_only});
        } else {
            trimmed_groups.push_back(group);
        }
    }
    if (!changed) {
        for (WitnessGroup& group : trimmed_groups) {
            std::vector<Item> kept = trim_witness_group(group, tight_reach);
            if (!same_witness_items(kept, group.items)) {
                group.items = std::move(kept);
                changed = true;
            }
        }
    }
    if (!changed || trimmed_groups.empty()) return false;
    ws.witness_groups = std::move(trimmed_groups);
    return true;
}

bool fallback_trim_on_refusal(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round,
                              const std::map<int, TrackedRail>& off, const std::string& base_planned,
                              WitnessState& ws, TrackLaying& retry) {
    {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": lay_tracks refused " << net_name(ctx.board, retry.refused) << " (" << retry.why
             << "), rail_items=" << ws.held_rail_corridors.size() << " sense_items=" << ws.held_sense_corridors.size();
        sweep_log(ctx, line.str());
    }
    if (!trim_witnesses_for_refused(ws.base_board, retry.refused, ws)) {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": no fallback witnesses remain, aborting retry";
        sweep_log(ctx, line.str());
        return false;
    }
    ws.rebuild_held();
    {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": fallback retrying with groups=" << ws.witness_groups.size()
             << " rail_items=" << ws.held_rail_corridors.size() << " sense_items=" << ws.held_sense_corridors.size();
        sweep_log(ctx, line.str());
    }
    retry = lay_tracks(base_planned, ctx.project, ctx.setup, off, ws.held_rail_corridors, ws.held_sense_corridors, retry.leading_used, retry.deferred_senses);
    retry.tried = true;
    if (retry.refused != no_net) {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": fallback still refused " << net_name(ctx.board, retry.refused) << " (" << retry.why << "), aborting retry";
        sweep_log(ctx, line.str());
        return false;
    }
    return true;
}

std::size_t promote_still_shut_groups(const std::vector<ShutPad>& shut, WitnessState& ws, bool direct_to_full) {
    std::size_t promoted = 0;
    for (WitnessGroup& group : ws.witness_groups) {
        if (!is_group_shut(group, shut)) continue;
        if (escalate_witness_group(group, direct_to_full)) ++promoted;
    }
    return promoted;
}

bool has_unheld_shut(const std::vector<ShutPad>& shut, const WitnessState& ws) {
    return std::any_of(shut.begin(), shut.end(), [&](const ShutPad& pad) {
        return ws.held_pins.count({pad.net, pad.pin}) == 0;
    });
}

bool try_promoted_lay(SweepContext& ctx, const std::map<int, TrackedRail>& off, const std::string& base_planned,
                      const std::vector<ShutPad>& shut, WitnessState& ws, TrackLaying& retry, std::string& retry_planned) {
    ws.rebuild_held();
    TrackLaying full_retry = lay_tracks(base_planned, ctx.project, ctx.setup, off, ws.held_rail_corridors, ws.held_sense_corridors, retry.leading_used, retry.deferred_senses);
    full_retry.tried = true;
    if (full_retry.refused != no_net) return false;
    std::string full_planned = with_laid(base_planned, ctx.board, full_retry);
    if (!own_fault(ctx.bare_check, full_planned, ctx.project, ctx.setup).empty()) return false;
    if (any_shut_still_blocked(full_planned, ctx.project, ctx.setup, shut)) return false;
    if (any_shut_still_blocked_after_stubs(full_planned, ctx.project, ctx.setup, ws.stub_setup, shut)) return false;
    retry = std::move(full_retry);
    retry_planned = std::move(full_planned);
    return true;
}

bool promote_full_witnesses_if_blocked(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round,
                                       const std::map<int, TrackedRail>& off, const std::string& base_planned,
                                       const std::vector<ShutPad>& shut, WitnessState& ws, TrackLaying& retry,
                                       std::string& retry_planned) {
    const bool bare_blocked = any_shut_still_blocked(retry_planned, ctx.project, ctx.setup, shut);
    const bool stub_blocked = !bare_blocked && any_shut_still_blocked_after_stubs(retry_planned, ctx.project, ctx.setup, ws.stub_setup, shut);
    if (!bare_blocked && !stub_blocked) return true;
    const std::vector<WitnessGroup> saved_groups = ws.witness_groups;
    for (const bool direct_to_full : {false, true}) {
        ws.witness_groups = saved_groups;
        bool promoted = false;
        for (WitnessGroup& group : ws.witness_groups)
            if (escalate_witness_group(group, direct_to_full)) promoted = true;
        if (promoted && try_promoted_lay(ctx, off, base_planned, shut, ws, retry, retry_planned)) {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
                 << ": escalated blocked witness (" << (direct_to_full ? "full" : "local_corridor")
                 << ", rail_items=" << ws.held_rail_corridors.size() << " sense_items=" << ws.held_sense_corridors.size() << ")";
            sweep_log(ctx, line.str());
            return true;
        }
    }
    ws.witness_groups = saved_groups;
    ws.rebuild_held();
    if (!bare_blocked) return true;
    std::ostringstream line;
    line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
         << ": shut pins still blocked, aborting retry";
    sweep_log(ctx, line.str());
    return false;
}

Readiness run_route_ready_retry(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round_num,
                                const std::string& suffix, const std::string& phase_label,
                                const std::string& planned_board, std::size_t ready_workers, double& judging_acc) {
    const auto started_at = std::chrono::steady_clock::now();
    ReadyOptions ready_options;
    ready_options.threads = ready_workers;
    ready_options.capture_pairs_checkpoint = true;
    const Readiness report = route_ready(planned_board, ctx.project, ctx.setup, ready_options);
    const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_at).count();
    judging_acc += dt;
    log_route_ready_result(ctx, sweep_index, seed, round_num, suffix, report, dt);
    if (!report.ready()) log_shut_details(ctx, sweep_index, seed, round_num, phase_label, report);
    return report;
}

bool accept_retry_if_better(const Readiness& candidate_ready, TrackLaying&& candidate_tracks,
                            std::string&& candidate_planned, Readiness& cur_ready, SeedRun& run) {
    if (!candidate_ready.ready() && candidate_ready.findings() >= run.ready->findings()) return false;
    cur_ready = candidate_ready;
    run.tracks = std::move(candidate_tracks);
    run.planned = std::move(candidate_planned);
    run.ready = candidate_ready;
    run.trial.held = run.ready->ready();
    return true;
}

bool run_bare_regression_fallback(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round,
                                  const std::map<int, TrackedRail>& off, const std::string& base_planned,
                                  std::size_t ready_workers, const std::vector<ShutPad>& last_shut, WitnessState& ws,
                                  Readiness& cur_ready, SeedRun& run, std::optional<Readiness>& fb_out) {
    const Nm tight_reach = static_cast<Nm>(constants::witness_exit_tight_reach.value);
    ws.tried_bare_fallback = true;
    ws.base_held.clear();
    for (WitnessGroup& group : ws.witness_groups) {
        if (is_group_shut(group, last_shut)) {
            escalate_witness_group(group, false);
        } else if (!group.apart) {
            std::vector<Item> trimmed = trim_witness_group(group, tight_reach);
            if (!trimmed.empty()) group.items = std::move(trimmed);
        }
    }
    ws.rebuild_held();
    {
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": regression fallback with rail_items=" << ws.held_rail_corridors.size()
             << " sense_items=" << ws.held_sense_corridors.size();
        sweep_log(ctx, line.str());
    }
    TrackLaying fb_tracks = lay_tracks(base_planned, ctx.project, ctx.setup, off, ws.held_rail_corridors, ws.held_sense_corridors, run.tracks.leading_used, run.tracks.deferred_senses);
    fb_tracks.tried = true;
    if (fb_tracks.refused != no_net) return false;
    std::string fb_planned = with_laid(base_planned, ctx.board, fb_tracks);
    if (!own_fault(ctx.bare_check, fb_planned, ctx.project, ctx.setup).empty()) return false;
    if (any_shut_still_blocked(fb_planned, ctx.project, ctx.setup, cur_ready.shut)) return false;
    const Readiness fb_ready = run_route_ready_retry(ctx, sweep_index, seed, round + 1, " bare-fallback", "bare-fallback",
                                                     fb_planned, ready_workers, run.judging);
    fb_out = fb_ready;
    return accept_retry_if_better(fb_ready, std::move(fb_tracks), std::move(fb_planned), cur_ready, run);
}

bool handle_retry_non_improvement(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round,
                                  const std::map<int, TrackedRail>& off, const std::string& base_planned,
                                  std::size_t ready_workers, const Readiness& retry_ready, WitnessState& ws,
                                  Readiness& cur_ready, SeedRun& run, bool& escalated_prev) {
    const bool regressed = retry_ready.findings() > run.ready->findings();
    const Readiness* next_ready = &retry_ready;
    std::optional<Readiness> fb_ready;
    if (regressed && !ws.tried_bare_fallback && !ws.base_held.empty()) {
        if (run_bare_regression_fallback(ctx, sweep_index, seed, round, off, base_planned, ready_workers,
                                         retry_ready.shut, ws, cur_ready, run, fb_ready))
            return true;
        if (fb_ready) next_ready = &*fb_ready;
    }
    const std::size_t promoted = promote_still_shut_groups(next_ready->shut, ws, false);
    if (promoted > 0) {
        ws.rebuild_held();
        escalated_prev = true;
        cur_ready = *next_ready;
        std::ostringstream line;
        line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
             << ": escalated " << promoted << " still-shut witness group(s) (rail_items="
             << ws.held_rail_corridors.size() << " sense_items=" << ws.held_sense_corridors.size() << ")";
        sweep_log(ctx, line.str());
        return true;
    }
    if (next_ready->findings() <= run.ready->findings() && has_unheld_shut(next_ready->shut, ws)) {
        cur_ready = *next_ready;
        return true;
    }
    const bool has_held = !ws.base_held.empty() || !ws.held_rail_corridors.empty() || !ws.held_sense_corridors.empty();
    if (ws.tried_bare_fallback || !has_held) return false;
    return run_bare_regression_fallback(ctx, sweep_index, seed, round, off, base_planned, ready_workers,
                                        retry_ready.shut, ws, cur_ready, run, fb_ready);
}

}

void log_route_ready_result(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round_num,
                            const std::string& suffix, const Readiness& report, double dt) {
    std::ostringstream line;
    line << std::fixed << std::setprecision(1)
         << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round " << round_num << suffix << " "
         << (report.ready() ? std::string("PASS") : "FAIL(" + std::to_string(report.findings()) + ")")
         << " (" << dt << "s, pairs=" << report.pairs_seconds << "s, ways=" << report.ways_seconds << "s)";
    sweep_log(ctx, line.str());
}

void log_shut_details(SweepContext& ctx, std::size_t sweep_index, std::uint64_t seed, std::size_t round_num,
                      const std::string& phase, const Readiness& report) {
    for (const ShutPad& shut : report.shut) {
        std::ostringstream detail;
        detail << "[pour_rails] sweep " << sweep_index << " seed " << seed << " " << phase << " round " << round_num
               << " shut: pin=" << shut.pin << " net=" << shut.net << " apart=" << (shut.apart ? 1 : 0) << " blockers=[";
        for (std::size_t b = 0; b < shut.blockers.size(); ++b) {
            if (b > 0) detail << ", ";
            detail << shut.blockers[b];
        }
        detail << "]";
        sweep_log(ctx, detail.str());
    }
}

void run_drop_hold_retries(SweepContext& ctx, std::size_t sweep_index, const std::map<int, TrackedRail>& off,
                           const std::string& base_planned, std::size_t ready_workers, SeedRun& run) {
    if (run.ready->ready() ||
        std::any_of(run.ready->split.begin(), run.ready->split.end(), [](const SplitPair& pair) { return pair.hard(); }) ||
        run.ready->shut.empty() ||
        (run.tracks.copper.empty() && run.tracks.sense.empty()))
        return;
    const std::uint64_t seed = run.trial.seed;
    WitnessState ws{loaded_board(base_planned, ctx.project, ctx.setup), ctx.setup, run.tracks.held, std::nullopt,
                    run.tracks.held, {}, {}, {}, {}, false};
    ws.stub_setup.stop_after = RouteStage::stubs;
    ws.stub_setup.passes = 0;
    ws.stub_setup.tidy = false;
    ws.stub_setup.progress = {};
    ws.reset_world(ws.base_held, {});
    Readiness cur_ready = *run.ready;
    const std::size_t limit = static_cast<std::size_t>(constants::drop_hold_rounds.value);
    bool escalated_prev = false;
    for (std::size_t round = 0; round < limit; ++round) {
        const std::size_t added = collect_round_witnesses(ctx, sweep_index, round, cur_ready, run, ws);
        if (added == 0 && !escalated_prev) break;
        escalated_prev = false;
        TrackLaying retry = lay_tracks(base_planned, ctx.project, ctx.setup, off, ws.held_rail_corridors, ws.held_sense_corridors, run.tracks.leading_used, run.tracks.deferred_senses);
        retry.tried = true;
        if (retry.refused != no_net && !fallback_trim_on_refusal(ctx, sweep_index, seed, round, off, base_planned, ws, retry))
            break;
        std::string retry_planned = with_laid(base_planned, ctx.board, retry);
        const std::string retry_fault = own_fault(ctx.bare_check, retry_planned, ctx.project, ctx.setup);
        if (!retry_fault.empty()) {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << " seed " << seed << " retry round " << (round + 1)
                 << ": own_fault (" << retry_fault << "), aborting retry";
            sweep_log(ctx, line.str());
            break;
        }
        if (!promote_full_witnesses_if_blocked(ctx, sweep_index, seed, round, off, base_planned, cur_ready.shut, ws, retry, retry_planned))
            break;
        {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round " << (round + 1) << " start";
            sweep_log(ctx, line.str());
        }
        const Readiness retry_ready = run_route_ready_retry(ctx, sweep_index, seed, round + 1, "", "retry",
                                                            retry_planned, ready_workers, run.judging);
        if (!accept_retry_if_better(retry_ready, std::move(retry), std::move(retry_planned), cur_ready, run) &&
            !handle_retry_non_improvement(ctx, sweep_index, seed, round, off, base_planned, ready_workers,
                                          retry_ready, ws, cur_ready, run, escalated_prev))
            break;
        if (run.ready->ready()) break;
    }
}

}
