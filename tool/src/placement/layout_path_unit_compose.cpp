#include "layout_path_unit_internal.hpp"

namespace schgen::layout::path_unit_detail {

namespace {

std::tuple<double, double, double, double, double> unit_moving_excess(const UnitState& state,
                                                                      const std::vector<std::size_t>& moving) {
    std::tuple<double, double, double, double, double> sum{0, 0, 0, 0, 0};
    for (const std::size_t each : moving) {
        const Score now = score_unit_pose(state, each, state.cursor->placement()[each]);
        std::get<0>(sum) += now.sensed;
        std::get<1>(sum) += now.excess;
        std::get<2>(sum) += now.total;
        std::get<3>(sum) += now.orient;
        std::get<4>(sum) += now.orient_body;
    }
    return sum;
}

bool refine_unit_part(UnitState& state, std::size_t part) {
    const Problem& problem = state.shared.problem;
    const auto& own_rules = state.item.rules;
    std::vector<std::size_t> moving{part};
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || rule->track > 0 || (rule->anchor != part && rule->member != part)) continue;
        const std::size_t sensor = other_end(*rule, part);
        if (state.shared.member[sensor] && state.seated[sensor] && state.unit[sensor] &&
            std::find(moving.begin(), moving.end(), sensor) == moving.end())
            moving.push_back(sensor);
    }
    const bool reorient_inductor =
        problem.parts[part].part_class == PartClass::inductor && !face_neutral(problem, part) &&
        std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
            if (rule->anchor != part && rule->member != part) return false;
            return inductor_sw_slot(problem, *rule, part, other_end(*rule, part), state.face).has_value();
        });
    const auto was = unit_moving_excess(state, moving);
    if (std::get<0>(was) == 0 && std::get<1>(was) == 0 && !reorient_inductor) return false;
    std::vector<Pose> from;
    for (const std::size_t each : moving) {
        from.push_back(state.cursor->placement()[each]);
        state.cursor->park(each);
        state.seated[each] = 0;
    }
    const auto put = [&](std::size_t each, const Pose& pose) {
        if (!state.cursor->seat(each, pose)) return false;
        state.seated[each] = 1;
        return true;
    };
    const std::optional<Choice> lead = choose_unit_seat(state, part);
    bool whole = lead && put(part, lead->pose);
    for (std::size_t index = 1; whole && index < moving.size(); ++index) {
        const std::vector<Choice> found = collect_seats(state, moving[index]);
        whole = !found.empty() && put(moving[index], found.front().pose);
    }
    const auto now = unit_moving_excess(state, moving);
    const bool less_excess = std::tie(std::get<0>(now), std::get<1>(now)) < std::tie(std::get<0>(was), std::get<1>(was));
    const bool same_excess = std::tie(std::get<0>(now), std::get<1>(now)) == std::tie(std::get<0>(was), std::get<1>(was));
    const bool better_inductor = reorient_inductor && same_excess &&
                                 std::tie(std::get<2>(now), std::get<3>(now), std::get<4>(now)) <
                                     std::tie(std::get<2>(was), std::get<3>(was), std::get<4>(was));
    const bool better = whole && (less_excess || better_inductor);
    if (!better) {
        for (const std::size_t each : moving)
            if (state.seated[each]) {
                state.cursor->park(each);
                state.seated[each] = 0;
            }
        for (std::size_t index = 0; index < moving.size(); ++index)
            if (!put(moving[index], from[index]))
                throw LayoutError("layout: " + problem.parts[moving[index]].reference +
                                  " cannot return to the seat it was composed at");
    }
    return better;
}

}

bool lift_unit_parts_and_taps(UnitState& state) {
    const Problem& problem = state.shared.problem;
    const std::size_t count = state.shared.count;
    for (std::size_t part = 0; part < count; ++part) {
        const bool kept = state.shared.member[part] && state.in_group[part] &&
                          !state.exiled.count(problem.parts[part].group);
        state.unit[part] = kept;
        state.seated[part] = state.in_group[part] && !state.shared.member[part];
    }
    for (std::size_t part = 0; part < count; ++part) {
        state.kept_own[part] = state.own[part] && state.unit[state.holder[part]];
        state.unit[part] = state.unit[part] || state.kept_own[part];
    }
    for (std::size_t part = 0; part < count; ++part) {
        if (!state.unit[part] || !state.shared.member[part] || state.cursor->parked(part)) continue;
        if (!state.cursor->movable_alone(part) && !state.cursor->release(part)) {
            const bool owns_pour = std::any_of(problem.reserves.begin(), problem.reserves.end(),
                                               [&](const Reserve& reserve) {
                                                   return reserve.pour && reserve.pour->owner == part;
                                               });
            if (owns_pour && (face_neutral(problem, part) || state.cursor->placement()[part].face == state.face)) {
                state.seated[part] = 1;
                state.unit[part] = 0;
                continue;
            }
            state.failed = problem.parts[part].reference + " cannot be lifted from its reserved field";
            return false;
        }
        state.cursor->park(part);
    }
    park_owned(*state.cursor, state.kept_own);
    std::vector<char> carried_net(problem.nets.size(), 0);
    for (std::size_t part = 0; part < count; ++part)
        if (state.unit[part] && state.shared.member[part])
            for (const int net : problem.parts[part].pad_nets)
                if (net != no_net) carried_net[static_cast<std::size_t>(net)] = 1;
    for (const Tap& tap : problem.constraints.taps) {
        if (!carried_net[static_cast<std::size_t>(tap.net)] || state.cursor->parked(tap.part)) continue;
        if (!state.cursor->movable_alone(tap.part) && !state.cursor->release(tap.part)) continue;
        state.cursor->park(tap.part);
    }
    for (std::size_t part = 0; part < count; ++part)
        if (!state.unit[part] && !state.cursor->parked(part) && !stays(problem.parts[part]) &&
            state.cursor->movable_alone(part) && !state.shared.protecting[part])
            state.cursor->park(part);
    return true;
}

bool seat_protection_leads(UnitState& state) {
    const Problem& problem = state.shared.problem;
    for (const NetOrder& rule : state.shared.orders) {
        if (!state.in_group[rule.anchor] || state.shared.member[rule.anchor] || state.cursor->parked(rule.lead) ||
            state.unit[rule.lead])
            continue;
        if (std::none_of(rule.rivals.begin(), rule.rivals.end(),
                         [&](std::size_t rival) { return state.unit[rival] != 0; }))
            continue;
        const PadGap pin = make_lead_pin_rule(problem, rule);
        if (!state.cursor->movable_alone(rule.lead) && !state.cursor->release(rule.lead)) {
            state.failed = "the protection part " + problem.parts[rule.lead].reference +
                           " cannot be lifted to be seated first on its net";
            return false;
        }
        state.cursor->park(rule.lead);
        std::vector<Choice> found;
        collect_beside(state, rule.lead, pin, found);
        std::optional<Pose> nearest;
        Nm closest = std::numeric_limits<Nm>::max();
        for (const Choice& seat : found) {
            const Nm gap = squared_pad_gap(problem, pin, state.cursor->placement()[rule.anchor], seat.pose);
            if (gap < closest) {
                closest = gap;
                nearest = seat.pose;
            }
        }
        if (!nearest || !state.cursor->seat(rule.lead, *nearest)) {
            state.failed = "the protection part " + problem.parts[rule.lead].reference +
                           " found no seat first on its net at " + problem.parts[rule.anchor].reference;
            return false;
        }
        state.unit[rule.lead] = 1;
    }
    return true;
}

bool compose_unit_order(UnitState& state, const std::string& lead) {
    const Problem& problem = state.shared.problem;
    const auto& own_rules = state.item.rules;
    bool started = std::any_of(state.item.group.begin(), state.item.group.end(), [&](std::size_t part) {
        return !state.shared.member[part] || state.seated[part] != 0;
    });
    for (;;) {
        std::optional<std::size_t> part;
        const PadGap* next = nullptr;
        for (std::size_t index = 0; index < own_rules.size(); ++index) {
            const PadGap* rule = own_rules[index];
            if (!rule_active(state, index) || state.seated[rule->anchor] == state.seated[rule->member]) continue;
            if (next && std::make_tuple(rule_senses(state, rule), rule_weight(state, rule), -rule->reach) <=
                            std::make_tuple(rule_senses(state, next), rule_weight(state, next), -next->reach))
                continue;
            next = rule;
            part = state.seated[rule->anchor] ? rule->member : rule->anchor;
        }
        if (part && try_seat_sensor_cluster(state, *part)) continue;
        if (!state.failed.empty()) return false;
        std::optional<Choice> choice;
        state.refusals.clear();
        if (part) {
            choice = choose_unit_seat(state, *part);
        } else {
            if (started) break;
            started = true;
            double heaviest = -1;
            for (const std::size_t candidate : state.item.group) {
                if (state.seated[candidate] || !state.unit[candidate] || problem.parts[candidate].group != lead)
                    continue;
                double sum = 0;
                for (std::size_t index = 0; index < own_rules.size(); ++index)
                    if (rule_active(state, index) &&
                        (own_rules[index]->anchor == candidate || own_rules[index]->member == candidate))
                        sum += rule_weight(state, own_rules[index]);
                if (sum > heaviest) {
                    heaviest = sum;
                    part = candidate;
                }
            }
            if (!part) break;
            choice = first_seat_for_unit(state, *part);
        }
        if (!choice || !state.cursor->seat(*part, choice->pose)) {
            state.failed = problem.parts[*part].reference + " has no legal seat on the " +
                           (state.face == Face::top ? "top" : "rear") + " face within " +
                           std::to_string(static_cast<int>(to_mm(state.shared.farthest))) +
                           " mm of the part it links to; refused most often by" + ranked_refusals(state);
            return false;
        }
        state.seated[*part] = 1;
        state.order_text += (state.order_text.empty() ? "" : ", ") + problem.parts[*part].reference;
        state.refused_at[*part] = ranked_refusals(state);
    }
    return true;
}

void refine_unit_rounds(UnitState& state) {
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::unit_rounds.value); ++round) {
        bool moved = false;
        for (const std::size_t part : state.item.group) {
            if (!state.shared.member[part] || !state.seated[part] || !state.unit[part]) continue;
            if (refine_unit_part(state, part)) moved = true;
        }
        if (!moved) break;
    }
}

bool apply_unit_to_kernel(UnitState& state) {
    const std::size_t count = state.shared.count;
    for (std::size_t part = 0; part < count; ++part)
        if (state.unit[part] && state.shared.member[part] && !state.seated[part]) {
            state.unit[part] = 0;
            for (std::size_t other = 0; other < count; ++other)
                if (state.kept_own[other] && state.holder[other] == part) state.kept_own[other] = state.unit[other] = 0;
        }
    const ConstructReport rebuilt = construct_owned(
        *state.cursor, state.shared.pitch, static_cast<Nm>(constants::construct_reach.value), false, &state.kept_own);
    if (!rebuilt.unseated.empty()) {
        state.failed = "the parts its parts own found no seat by rule beside them:";
        for (const std::string& left : rebuilt.unseated) state.failed += " " + left;
        for (const std::string& cause : rebuilt.causes) state.failed += "; " + cause;
        return false;
    }
    std::vector<Move> composed;
    for (std::size_t part = 0; part < count; ++part)
        if (state.unit[part] && !state.cursor->parked(part)) composed.push_back({part, state.cursor->placement()[part]});
    Kernel& kernel = state.shared.kernel;
    state.cursor = &kernel;
    kernel.restore(state.before);
    for (const Move& move : composed)
        if (!kernel.movable_alone(move.part)) kernel.release(move.part);
    if (!kernel.force(composed)) {
        state.failed = "the composed unit cannot carry the copper fields of its parts";
        return false;
    }
    return true;
}

}
