#include "layout_path_unit_internal.hpp"

namespace schgen::layout::path_unit_detail {

namespace {

void add_inductor_orient(const Problem& problem, const PadGap& rule, double wt, std::size_t ind, const Pose& ind_pose,
                         std::size_t sw_slot, std::size_t other_part, const Pose& other_pose, Score& sum) {
    const Point sw_mid = middle(pads_at(problem, ind, ind_pose, {sw_slot}));
    const Point other_mid = middle(pads_at(problem, ind, ind_pose, {1 - sw_slot}));
    const Point other_pads_mid = middle(pads_at(problem, other_part, other_pose, names_of(rule, other_part)));
    const Point other_body_mid = middle(gate_at(problem, other_part, other_pose));
    sum.orient += wt * apart(sw_mid, other_pads_mid);
    sum.orient_body += wt * (apart(sw_mid, other_body_mid) - apart(other_mid, other_body_mid));
}

void add_unseated_rule_score(const UnitState& state, std::size_t index, std::size_t part, const Pose& pose,
                             std::size_t peer, Score& sum) {
    const Problem& problem = state.shared.problem;
    const auto& own_rules = state.item.rules;
    const PadGap* rule = own_rules[index];
    const Point mine = middle(pads_at(problem, part, pose, names_of(*rule, part)));
    double nearest = std::numeric_limits<double>::max();
    for (std::size_t beyond = 0; beyond < own_rules.size(); ++beyond) {
        const PadGap* next = own_rules[beyond];
        if (beyond == index || !rule_active(state, beyond) || (next->anchor != peer && next->member != peer)) continue;
        const std::size_t far = other_end(*next, peer);
        if (!state.seated[far] || far == part) continue;
        nearest = std::min(nearest,
                           apart(mine, middle(pads_at(problem, far, state.cursor->placement()[far], names_of(*next, far)))));
    }
    if (nearest < std::numeric_limits<double>::max()) sum.total += rule_weight(state, rule) * nearest;
}

void collect_between(UnitState& state, std::size_t part, std::vector<Choice>& found) {
    const Problem& problem = state.shared.problem;
    const auto& own_rules = state.item.rules;
    double x = 0, y = 0, sum = 0;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || (rule->anchor != part && rule->member != part)) continue;
        const std::size_t peer = other_end(*rule, part);
        if (!state.seated[peer]) continue;
        const Point at = middle(pads_at(problem, peer, state.cursor->placement()[peer], names_of(*rule, peer)));
        const double wt = rule_weight(state, rule);
        x += wt * static_cast<double>(at.x);
        y += wt * static_cast<double>(at.y);
        sum += wt;
    }
    if (sum == 0) return;
    const Point centre{static_cast<Nm>(x / sum), static_cast<Nm>(y / sum)};
    for (const Point by : state.shared.centre_ring)
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{{on_grid(centre.x + by.x, state.shared.pitch), on_grid(centre.y + by.y, state.shared.pitch)},
                            static_cast<Turn>(turn), state.face};
            if (seat_refused(state, part, pose)) continue;
            found.push_back({score_unit_pose(state, part, pose), pose});
        }
}

bool has_rule_between(const UnitState& state, std::size_t first, std::size_t second, bool heavy) {
    const auto& own_rules = state.item.rules;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (rule_active(state, index) && (rule->track > 0) == heavy &&
            ((rule->anchor == first && rule->member == second) || (rule->anchor == second && rule->member == first)))
            return true;
    }
    return false;
}

void find_waiting_sensors(const UnitState& state, std::size_t part, std::vector<std::size_t>& waiting,
                          std::vector<std::size_t>& partners) {
    const auto& own_rules = state.item.rules;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || rule->track > 0 || (rule->anchor != part && rule->member != part)) continue;
        const std::size_t sensor = other_end(*rule, part);
        if (state.seated[sensor] || !state.shared.member[sensor] || !state.unit[sensor]) continue;
        bool ready = true;
        std::vector<std::size_t> needed;
        for (std::size_t other = 0; other < own_rules.size(); ++other) {
            const PadGap* tie = own_rules[other];
            if (!rule_active(state, other) || (tie->anchor != sensor && tie->member != sensor)) continue;
            const std::size_t peer = other_end(*tie, sensor);
            if (peer == part || state.seated[peer]) continue;
            if (state.shared.member[peer] && state.unit[peer] && has_rule_between(state, part, peer, true))
                needed.push_back(peer);
            else
                ready = false;
        }
        if (!ready || std::find(waiting.begin(), waiting.end(), sensor) != waiting.end()) continue;
        waiting.push_back(sensor);
        for (const std::size_t peer : needed)
            if (std::find(partners.begin(), partners.end(), peer) == partners.end()) partners.push_back(peer);
    }
}

}

Score score_unit_pose(const UnitState& state, std::size_t part, const Pose& pose) {
    const Problem& problem = state.shared.problem;
    const auto& own_rules = state.item.rules;
    Score sum;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || (rule->anchor != part && rule->member != part)) continue;
        const std::size_t peer = other_end(*rule, part);
        if (!state.seated[peer]) {
            add_unseated_rule_score(state, index, part, pose, peer, sum);
            continue;
        }
        const Pose& anchor = rule->anchor == part ? pose : state.cursor->placement()[rule->anchor];
        const Pose& held = rule->member == part ? pose : state.cursor->placement()[rule->member];
        const double gap = std::sqrt(static_cast<double>(squared_pad_gap(problem, *rule, anchor, held)));
        const double wt = rule_weight(state, rule);
        if (rule_senses(state, rule)) sum.sensed += std::max(0.0, gap - static_cast<double>(rule->reach));
        else sum.excess += wt * std::max(0.0, gap - static_cast<double>(rule->reach));
        sum.total += wt * gap;
        const Pose& peer_pose = state.cursor->placement()[peer];
        if (const auto sw_slot = inductor_sw_slot(problem, *rule, part, peer, pose.face))
            add_inductor_orient(problem, *rule, wt, part, pose, *sw_slot, peer, peer_pose, sum);
        else if (const auto peer_sw = inductor_sw_slot(problem, *rule, peer, part, peer_pose.face))
            add_inductor_orient(problem, *rule, wt, peer, peer_pose, *peer_sw, part, pose, sum);
    }
    std::optional<Box> hull = gate_at(problem, part, pose);
    for (const std::size_t other : state.item.group)
        if (state.seated[other] && state.shared.member[other])
            hull = united(*hull, gate_at(problem, other, state.cursor->placement()[other]));
    sum.spread = static_cast<double>(hull->width()) * static_cast<double>(hull->height());
    return sum;
}

bool seat_refused(UnitState& state, std::size_t part, const Pose& pose) {
    const Problem& problem = state.shared.problem;
    for (const NetOrder& rule : state.shared.orders) {
        if (!state.in_group[rule.anchor] || state.cursor->parked(rule.lead) ||
            std::find(rule.rivals.begin(), rule.rivals.end(), part) == rule.rivals.end())
            continue;
        if (net_order_met(problem, rule, state.cursor->placement(), part, &pose, nullptr)) continue;
        ++state.refusals["protection order of " + problem.parts[rule.lead].reference];
        return true;
    }
    const std::optional<Violation> found = state.cursor->seat_rejection(part, pose);
    if (!found) return false;
    ++state.refusals[std::string(breach_name(found->kind)) +
                     (found->other < state.shared.count && found->other != part
                          ? " " + problem.parts[found->other].reference
                          : std::string())];
    if (found->kind == Breach::dispersion) state.dispersed.insert(problem.parts[part].group);
    return true;
}

void collect_beside(UnitState& state, std::size_t part, const PadGap& rule, std::vector<Choice>& found) {
    const Problem& problem = state.shared.problem;
    const std::size_t peer = other_end(rule, part);
    const Box pins = pads_at(problem, peer, state.cursor->placement()[peer], names_of(rule, peer));
    const Nm pitch = state.shared.pitch;
    const Nm slide_pitch = state.shared.slide_pitch;
    for (int turn = 0; turn < turn_count; ++turn) {
        const Box local = pads_at(problem, part, Pose{{0, 0}, static_cast<Turn>(turn), state.face}, names_of(rule, part));
        const Box body = placed(problem.footprints[problem.parts[part].footprint].on(state.face).gate_box, Point{0, 0},
                                static_cast<Turn>(turn));
        for (const Side side : {Side::west, Side::east, Side::north, Side::south})
            for (int slide = -static_cast<int>(((side == Side::east || side == Side::west) ? body.height() : body.width()) /
                                                2 / slide_pitch),
                     last = -slide;
                 slide <= last; ++slide)
                for (Nm gap = 0, legal = -1; gap <= state.shared.farthest; gap += pitch) {
                    if (legal >= 0 && (gap - legal) % slide_pitch != 0) continue;
                    Point at;
                    const Nm along = static_cast<Nm>(slide) * slide_pitch;
                    if (side == Side::east || side == Side::west) {
                        at.x = side == Side::east ? pins.x1 + gap - local.x0 : pins.x0 - gap - local.x1;
                        at.y = middle(pins).y - middle(local).y + along;
                    } else {
                        at.y = side == Side::south ? pins.y1 + gap - local.y0 : pins.y0 - gap - local.y1;
                        at.x = middle(pins).x - middle(local).x + along;
                    }
                    const Pose pose{{on_grid(at.x, pitch), on_grid(at.y, pitch)}, static_cast<Turn>(turn), state.face};
                    if (seat_refused(state, part, pose)) continue;
                    found.push_back({score_unit_pose(state, part, pose), pose});
                    if (legal < 0) legal = gap;
                    if (gap - legal >= static_cast<Nm>(state.shared.slides) * slide_pitch) break;
                }
    }
}

std::vector<Choice> collect_seats(UnitState& state, std::size_t part) {
    std::vector<Choice> found;
    for (std::size_t index = 0; index < state.item.rules.size(); ++index) {
        const PadGap* rule = state.item.rules[index];
        if (!rule_active(state, index) || (rule->anchor != part && rule->member != part) ||
            !state.seated[other_end(*rule, part)])
            continue;
        collect_beside(state, part, *rule, found);
    }
    collect_between(state, part, found);
    std::stable_sort(found.begin(), found.end(), [](const Choice& a, const Choice& b) { return a.score < b.score; });
    return found;
}

std::optional<Choice> choose_unit_seat(UnitState& state, std::size_t part) {
    const std::vector<Choice> found = collect_seats(state, part);
    if (found.empty()) return std::nullopt;
    std::vector<std::size_t> waiting, partners;
    find_waiting_sensors(state, part, waiting, partners);
    if (waiting.empty()) return found.front();
    std::optional<Choice> best;
    Score best_joint;
    const std::size_t tried = std::min(found.size(), static_cast<std::size_t>(constants::unit_lookahead.value));
    for (std::size_t index = 0; index < tried; ++index) {
        if (!state.cursor->seat(part, found[index].pose)) continue;
        state.seated[part] = 1;
        Score joint = found[index].score;
        bool placeable = true;
        std::vector<std::size_t> trial;
        for (const std::size_t each : partners) {
            const std::vector<Choice> seats = collect_seats(state, each);
            if (seats.empty() || !state.cursor->seat(each, seats.front().pose)) {
                placeable = false;
                break;
            }
            state.seated[each] = 1;
            trial.push_back(each);
            joint.excess += seats.front().score.excess;
            joint.total += seats.front().score.total;
        }
        for (std::size_t at = 0; placeable && at < waiting.size(); ++at) {
            const std::vector<Choice> seats = collect_seats(state, waiting[at]);
            if (seats.empty()) {
                placeable = false;
                break;
            }
            joint.excess += seats.front().score.excess;
            joint.total += seats.front().score.total;
        }
        for (const std::size_t each : trial) {
            state.cursor->park(each);
            state.seated[each] = 0;
        }
        state.cursor->park(part);
        state.seated[part] = 0;
        if (placeable && (!best || joint < best_joint)) {
            best = found[index];
            best_joint = joint;
        }
    }
    return best ? best : std::optional<Choice>(found.front());
}

std::optional<Choice> first_seat_for_unit(UnitState& state, std::size_t part) {
    const Pose from = state.before.placement[part];
    const Nm pitch = state.shared.pitch;
    const Nm farthest = state.shared.farthest;
    const Nm slide_pitch = state.shared.slide_pitch;
    for (const Nm reach : {static_cast<Nm>(constants::ring_limit.value), farthest})
        for (const Point by : seat_ring(reach == farthest ? slide_pitch : pitch, reach, {0, 0}))
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{{on_grid(from.at.x + by.x, pitch), on_grid(from.at.y + by.y, pitch)},
                                static_cast<Turn>((static_cast<int>(from.turn) + turn) % turn_count), state.face};
                if (!seat_refused(state, part, pose)) return Choice{{}, pose};
            }
    return std::nullopt;
}

}
