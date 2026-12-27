#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

bool shifted_courts_overlap(const std::vector<Box>& boxes, const std::vector<Disc>& discs, Point shift,
                            const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs) {
    if (shift.x == 0 && shift.y == 0) return detail::courts_overlap(boxes, discs, other_boxes, other_discs);
    for (const Box& box : boxes) {
        const Box shifted_box = shifted(box, shift);
        for (const Box& other_box : other_boxes)
            if (overlaps(shifted_box, other_box)) return true;
        for (const Disc& other_disc : other_discs)
            if (overlaps(shifted_box, other_disc)) return true;
    }
    for (const Disc& disc : discs) {
        const Disc shifted_disc{shifted(disc.centre, shift), disc.radius};
        for (const Box& other_box : other_boxes)
            if (overlaps(other_box, shifted_disc)) return true;
        for (const Disc& other_disc : other_discs)
            if (overlaps(shifted_disc, other_disc)) return true;
    }
    return false;
}

bool bucket_courts_clash(const Kernel& kernel, const std::vector<std::size_t>& bucket,
                         const KernelDetail::Shape& cand, const Box& cand_court_bound, Point shift,
                         Face face, std::size_t skip_part, const std::vector<char>* moved,
                         bool skip_non_fixed, const BlockerPolicy* policy, std::uint32_t* seen, std::uint32_t mark) {
    for (const std::size_t other : bucket) {
        if (seen) {
            if (seen[other] == mark) continue;
            seen[other] = mark;
        } else if (other == skip_part) {
            continue;
        }
        if ((moved && (*moved)[other]) || kernel.placement()[other].face != face) continue;
        if (skip_non_fixed) {
            const bool immovable = kernel.problem().parts[other].fixed ||
                                   (policy && policy->allow_blocker && !policy->allow_blocker(policy->context, other));
            if (!immovable) continue;
        }
        const KernelDetail::Shape& other_shape = KernelDetail::shape_at(kernel, other);
        if (other_shape.courts.empty() && other_shape.discs.empty()) continue;
        const Box& ob = other_shape.court_bound;
        if (!(cand_court_bound.x0 < ob.x1 && ob.x0 < cand_court_bound.x1 &&
              cand_court_bound.y0 < ob.y1 && ob.y0 < cand_court_bound.y1))
            continue;
        if (shifted_courts_overlap(cand.courts, cand.discs, shift, other_shape.courts, other_shape.discs))
            return true;
    }
    return false;
}

void sort_unique_ids(std::vector<std::size_t>& ids) {
    const std::size_t n = ids.size();
    if (n <= 1) return;
    if (n == 2) {
        if (ids[0] == ids[1]) ids.pop_back();
        else if (ids[0] > ids[1]) std::swap(ids[0], ids[1]);
        return;
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

bool is_corridor_guest_of(const Problem& problem, std::size_t part, std::size_t owner) {
    for (const Reserve& reserve : problem.reserves) {
        if (reserve.pour || reserve.members.size() != 1 || reserve.members.front() != owner) continue;
        if (std::find(reserve.guests.begin(), reserve.guests.end(), part) != reserve.guests.end()) return true;
    }
    return false;
}

bool part_shares_net(const Part& item, int net) {
    return net != no_net && std::find(item.pad_nets.begin(), item.pad_nets.end(), net) != item.pad_nets.end();
}

bool smd_hits_foreign_exit_seat(const Problem& problem, const Part& item, const Box& gate,
                                const KernelDetail::Shape& other_shape) {
    if (other_shape.exits.empty()) return false;
    const Nm clear = problem.rules.copper_clearance;
    if (detail::aabb_apart(other_shape.lane, gate, clear) || gap_at_least(other_shape.lane, gate, clear))
        return false;
    for (const KernelDetail::Exit& exit : other_shape.exits) {
        if (part_shares_net(item, exit.net)) continue;
        const Nm exit_clear = exit.net == no_net ? clear : problem.nets[static_cast<std::size_t>(exit.net)].clearance;
        const Nm need = std::max(clear, exit_clear);
        if (detail::aabb_apart(exit.hull, gate, need)) continue;
        if (!gap_at_least(gate, exit.seat, need)) return true;
    }
    return false;
}

}

namespace detail {

Nm mlcc_edge_clearance(const Problem& problem, const Part& item, bool has_holes) {
    if (problem.rules.edge_clearance > 0 && is_smd_mlcc(item, has_holes))
        return std::max(problem.rules.edge_clearance, static_cast<Nm>(constants::mlcc_edge_clearance.value));
    return problem.rules.edge_clearance;
}

bool module_body_clearance_met(const Problem& problem, const Board& board, const Part& item, Face face,
                               const Box& bound) {
    if (!board.module_body || face != Face::top || item.core_exempt) return true;
    return gap_at_least(bound, *board.module_body,
                        module_gap_needed(item.height ? *item.height : Nm{0}, problem.rules.module_stack_height,
                                          problem.rules.module_clearance, problem.rules.tall_module_clearance));
}

}

bool KernelDetail::proto_reserve_blocks(const Kernel& kernel, std::size_t part, const ProtoShape& proto,
                                        const Pose& pose) {
    if (kernel.reserve_boxes_.empty()) return false;
    const Box bound = shifted(proto.shape.bound, pose.at);
    const bool has_holes = !proto.shape.holes.empty();
    for (std::size_t reserve = 0; reserve < kernel.reserve_boxes_.size(); ++reserve) {
        if (overlaps(bound, kernel.reserve_boxes_[reserve]) &&
            detail::reserve_blocks_part(kernel.problem_, *kernel.field_state_, kernel.index_->reserve_guest,
                                        reserve, part, pose.face, has_holes))
            return true;
    }
    return false;
}

bool KernelDetail::accept_blocker(const Kernel& kernel, std::size_t part, std::size_t other,
                                  const std::vector<char>& moved, std::vector<std::size_t>* blockers,
                                  const BlockerPolicy* policy) {
    if (other == part || !blockers || moved[other] || kernel.problem_.parts[other].fixed) return false;
    if (policy) {
        if (policy->allow_blocker && !policy->allow_blocker(policy->context, other)) return false;
        if (policy->max_groups > 0) {
            const std::size_t group = policy->group_of ? policy->group_of[other] : other;
            auto& groups = kernel.scratch_blocker_groups_;
            if (std::find(groups.begin(), groups.end(), group) == groups.end()) {
                if (groups.size() >= policy->max_groups) return false;
                groups.push_back(group);
            }
        }
    }
    blockers->push_back(other);
    return true;
}

bool KernelDetail::fast_face_rules_reject(const Kernel& kernel, std::size_t part, const Box& gate, Face face,
                                          const std::vector<char>* moved) {
    const auto& rules_idx = kernel.problem().constraints.face_pairs;
    const Nm guard = kernel.problem().rules.compare_guard;
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + guard;
    for (const std::size_t index : kernel.index_->face_rules[part]) {
        const FacePair& rule = rules_idx[index];
        const bool first = rule.first == part;
        const std::size_t peer = first ? rule.second : rule.first;
        if (peer == part || kernel.absent_[peer] || (moved && (*moved)[peer])) continue;
        if (!detail::face_pair_met(kernel.problem(), kernel.board(), rule, first, gate, face,
                                   kernel.shapes_[peer].gate, kernel.placement_[peer].face, under_margin))
            return true;
    }
    return false;
}

bool KernelDetail::fast_pad_rules_reject(const Kernel& kernel, std::size_t part, const ProtoShape& proto,
                                         const Pose& pose, const std::vector<char>* moved) {
    const Nm guard = kernel.problem().rules.compare_guard;
    const auto& pad_gaps = kernel.problem().constraints.pad_gaps;
    for (const std::size_t index : kernel.index_->pad_rules[part]) {
        const PadGap& rule = pad_gaps[index];
        const std::size_t peer = rule.anchor == part ? rule.member : rule.anchor;
        if (peer == part || kernel.absent_[peer] || (moved && (*moved)[peer])) continue;
        const bool part_is_anchor = rule.anchor == part;
        const auto& part_names = part_is_anchor ? rule.anchor_names : rule.member_names;
        const auto& peer_names = part_is_anchor ? rule.member_names : rule.anchor_names;
        const Nm best = detail::named_gap_boxes(proto.shape.named, pose.at, part_names,
                                                kernel.shapes_[peer].named, Point{0, 0}, peer_names);
        if (!detail::gap_within_sense(rule.sense, kernel.pad_gap_limit(index), best, guard)) return true;
    }
    return false;
}

bool KernelDetail::shape_courts_clash_in_cells(const Kernel& kernel, const Shape& cand, Box query_box, Point shift,
                                               Face face, std::size_t skip_part, const std::vector<char>* moved,
                                               bool skip_non_fixed, const BlockerPolicy* policy) {
    const Box cand_court_bound = (shift.x == 0 && shift.y == 0) ? cand.court_bound : shifted(cand.court_bound, shift);
    const Nm cx0 = detail::cell_of(query_box.x0), cx1 = detail::cell_of(query_box.x1);
    const Nm cy0 = detail::cell_of(query_box.y0), cy1 = detail::cell_of(query_box.y1);
    std::uint32_t mark = 0;
    std::uint32_t* seen = nullptr;
    if (cx1 > cx0 || cy1 > cy0) {
        if (++kernel.neighbour_epoch_ == 0) {
            std::fill(kernel.seen_neighbour_.begin(), kernel.seen_neighbour_.end(), 0);
            kernel.neighbour_epoch_ = 1;
        }
        mark = kernel.neighbour_epoch_;
        seen = kernel.seen_neighbour_.data();
        if (skip_part < kernel.seen_neighbour_.size()) seen[skip_part] = mark;
    }
    if (cx0 >= kernel.flat_col0_ && cx1 < kernel.flat_col0_ + kernel.flat_cols_ &&
        cy0 >= kernel.flat_row0_ && cy1 < kernel.flat_row0_ + kernel.flat_rows_) {
        const auto* flat = kernel.flat_cells_.data();
        const Nm row_span = cy1 - cy0 + 1;
        for (Nm column = cx0; column <= cx1; ++column) {
            const auto* col_cells = flat + static_cast<std::size_t>(
                (column - kernel.flat_col0_) * kernel.flat_rows_ + (cy0 - kernel.flat_row0_));
            for (Nm offset = 0; offset < row_span; ++offset)
                if (bucket_courts_clash(kernel, col_cells[offset], cand, cand_court_bound, shift,
                                        face, skip_part, moved, skip_non_fixed, policy, seen, mark))
                    return true;
        }
        return false;
    }
    for (Nm column = cx0; column <= cx1; ++column)
        for (Nm row = cy0; row <= cy1; ++row) {
            const std::vector<std::size_t>* bucket = kernel.find_bucket(column, row);
            if (bucket && bucket_courts_clash(kernel, *bucket, cand, cand_court_bound, shift,
                                              face, skip_part, moved, skip_non_fixed, policy, seen, mark))
                return true;
        }
    return false;
}

bool KernelDetail::validate_attempt_moves(const Kernel& kernel, const std::vector<Move>& moves,
                                          std::vector<char>& moved, std::size_t& moved_count, bool& has_reserve) {
    for (const auto& move : moves) {
        const Part& item = kernel.problem_.parts.at(move.part);
        if (item.fixed || moved[move.part]) return false;
        if (move.pose.face != kernel.placement_[move.part].face && !kernel.problem_.footprints[item.footprint].flippable)
            return false;
        if (kernel.fast_self_reject(move.part, kernel.proto_of(move.part, move.pose.face, move.pose.turn), move.pose))
            return false;
        moved[move.part] = 1;
        ++moved_count;
        if (!kernel.field_state_->fields[move.part].empty()) has_reserve = true;
    }
    for (const auto& move : moves) {
        if (kernel.fast_rule_reject(move.part, kernel.proto_of(move.part, move.pose.face, move.pose.turn),
                                    move.pose, &moved))
            return false;
    }
    return true;
}

bool KernelDetail::attempt_single_move(Kernel& kernel, const Move& move, const std::vector<Move>& waiting,
                                       const std::vector<char>& moved, std::vector<std::size_t>* blockers, bool keep,
                                       const BlockerPolicy* policy) {
    const std::size_t part = move.part;
    const Pose& pose = move.pose;
    const Nm guard = kernel.problem_.rules.compare_guard;
    const ProtoShape& proto = kernel.proto_of(part, pose.face, pose.turn);
    if (proto_reserve_blocks(kernel, part, proto, pose)) return false;
    if (!proto.shape.courts.empty() || !proto.shape.discs.empty()) {
        if (shape_courts_clash_in_cells(kernel, proto.shape, shifted(proto.shape.court_bound, pose.at), pose.at,
                                        pose.face, part, &moved, blockers != nullptr, policy))
            return false;
    }
    kernel.fill_shape(part, pose, kernel.scratch_shape_);
    kernel.scratch_blocker_groups_.clear();
    bool sound = true;
    kernel.geometry_breaches(part, kernel.scratch_shape_, pose, guard, false, [&](const Violation& found) {
        if (accept_blocker(kernel, part, found.other, moved, blockers, policy)) return false;
        sound = false;
        return true;
    }, false);
    if (!sound) return false;
    kernel.note_taps_part(part);
    if (kernel.rule_breaches(part, kernel.scratch_shape_, pose, guard, &moved, false,
                             [](const Violation&) { return true; }, false))
        return false;
    if (keep && (!blockers || blockers->empty())) {
        commit_single_placed(kernel, part, pose, false);
        kernel.carry_waiting(waiting);
        if (kernel.checking_) kernel.verify();
    }
    return true;
}

bool KernelDetail::prefill_multi_moves(Kernel& kernel, const std::vector<Move>& moves, const std::vector<char>& moved,
                                         std::vector<std::size_t>* blockers, const BlockerPolicy* policy) {
    for (const auto& move : moves) {
        const ProtoShape& proto = kernel.proto_of(move.part, move.pose.face, move.pose.turn);
        if (proto_reserve_blocks(kernel, move.part, proto, move.pose)) return false;
        if (!proto.shape.courts.empty() || !proto.shape.discs.empty()) {
            if (shape_courts_clash_in_cells(kernel, proto.shape, shifted(proto.shape.court_bound, move.pose.at),
                                            move.pose.at, move.pose.face, kernel.placement_.size(), &moved,
                                            blockers != nullptr, policy))
                return false;
        }
    }
    for (const auto& move : moves) {
        kernel.fill_shape(move.part, move.pose, kernel.spares_[move.part]);
        if (kernel.self_breach(move.part, kernel.spares_[move.part], move.pose)) return false;
    }
    return true;
}

void KernelDetail::apply_multi_moves(Kernel& kernel, const std::vector<Move>& moves, bool prefilled, bool has_reserve,
                                       std::vector<Pose>& before, std::vector<Box>& boxes) {
    before.clear();
    before.reserve(moves.size());
    for (const auto& move : moves) {
        before.push_back(kernel.placement_[move.part]);
        kernel.remove(move.part);
        kernel.placement_[move.part] = move.pose;
        if (!prefilled) kernel.fill_shape(move.part, move.pose, kernel.spares_[move.part]);
        std::swap(kernel.shapes_[move.part], kernel.spares_[move.part]);
        kernel.insert(move.part);
    }
    if (has_reserve) std::swap(kernel.reserve_boxes_, boxes);
}

bool KernelDetail::check_multi_moves(const Kernel& kernel, const std::vector<Move>& moves,
                                     const std::vector<char>& moved, std::vector<std::size_t>* blockers,
                                     const BlockerPolicy* policy) {
    const Nm guard = kernel.problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    for (const auto& move : moves) {
        const std::size_t part = move.part;
        const Shape& shape = kernel.shapes_[part];
        const Pose& pose = kernel.placement_[part];
        bool sound = true;
        kernel.geometry_breaches(part, shape, pose, guard, false, [&](const Violation& found) {
            if (accept_blocker(kernel, part, found.other, moved, blockers, policy)) return false;
            sound = false;
            return true;
        }, false);
        if (!sound) return false;
        if (kernel.rule_breaches(part, shape, pose, guard, &moved, false, reject, false)) return false;
    }
    return true;
}

bool KernelDetail::check_carried_reserves(const Kernel& kernel, const std::vector<std::size_t>& carried,
                                          const std::vector<char>& moved, std::vector<std::size_t>* blockers,
                                          const BlockerPolicy* policy) {
    for (const std::size_t reserve : carried) {
        const Box field = kernel.reserve_boxes_[reserve];
        kernel.neighbours_into(field, kernel.placement_.size(), kernel.scratch_aux_peers_, 0, false);
        for (const std::size_t other : kernel.scratch_aux_peers_) {
            if (moved[other] || !overlaps(kernel.shapes_[other].bound, field)) continue;
            if (!detail::reserve_blocks_part(kernel.problem_, *kernel.field_state_, kernel.index_->reserve_guest,
                                             reserve, other, kernel.placement_[other].face,
                                             !kernel.shapes_[other].holes.empty()))
                continue;
            if (!accept_blocker(kernel, kernel.placement_.size(), other, moved, blockers, policy)) return false;
        }
    }
    return true;
}

void KernelDetail::rollback_multi_moves(Kernel& kernel, const std::vector<Move>& moves, const std::vector<Pose>& before,
                                          bool has_reserve, std::vector<Box>& boxes) {
    for (std::size_t index = 0; index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        kernel.remove(part);
        kernel.placement_[part] = before[index];
        std::swap(kernel.shapes_[part], kernel.spares_[part]);
        kernel.insert(part);
    }
    if (has_reserve) std::swap(kernel.reserve_boxes_, boxes);
}

bool Kernel::fast_self_reject(std::size_t part, const ProtoShape& proto, const Pose& pose) const {
    const Part& item = problem_.parts[part];
    if (pose.face == Face::bottom && item.top_only) return true;
    if (item.corner && pose.at != corner_site(board_, *item.corner)) return true;
    const Box outline = board_.outline();
    const bool has_holes = !proto.shape.holes.empty();
    const bool mlcc = problem_.rules.edge_clearance > 0 && detail::is_smd_mlcc(item, has_holes);
    const Nm edge = mlcc ? std::max(problem_.rules.edge_clearance, static_cast<Nm>(constants::mlcc_edge_clearance.value))
                         : problem_.rules.edge_clearance;
    if (proto.shape.pads && !inside(shifted(*proto.shape.pads, pose.at), grown(outline, -edge))) return true;
    if (mlcc && !inside(shifted(proto.shape.body, pose.at), grown(outline, -edge))) return true;
    const Box gate = shifted(proto.shape.gate, pose.at);
    if (!item.edge && problem_.rules.edge_setback > 0 &&
        !inside(gate, grown(outline, -problem_.rules.edge_setback)))
        return true;
    if (problem_.rules.via_edge > 0 && !proto.shape.via_sites.empty() &&
        !inside(shifted(proto.via_sites_bound, pose.at), grown(outline, -problem_.rules.via_edge)))
        return true;
    if (!item.fixed && !item.edge && !proto.has_odd_exit && !proto.shape.exits.empty() &&
        !inside(shifted(proto.exits_bound, pose.at), grown(outline, -problem_.rules.edge_clearance)))
        return true;
    if (!detail::module_body_clearance_met(problem_, board_, item, pose.face, shifted(proto.shape.bound, pose.at)))
        return true;
    if (item.edge && !edge_met_gate(item, gate, pose)) return true;
    return false;
}

bool Kernel::fast_rule_reject(std::size_t part, const ProtoShape& proto, const Pose& pose,
                              const std::vector<char>* moved) const {
    if (!index_->face_rules[part].empty() &&
        KernelDetail::fast_face_rules_reject(*this, part, shifted(proto.shape.gate, pose.at), pose.face, moved))
        return true;
    return KernelDetail::fast_pad_rules_reject(*this, part, proto, pose, moved);
}

bool Kernel::same_face_courts_clash(std::size_t part, const ProtoShape& proto, const Pose& pose) const {
    const Shape& base = proto.shape;
    if (base.courts.empty() && base.discs.empty()) return false;
    return KernelDetail::shape_courts_clash_in_cells(*this, base, shifted(base.court_bound, pose.at), pose.at,
                                                     pose.face, part, nullptr, false);
}

bool Kernel::crowds_escape(std::size_t part, const Pose& pose, const std::vector<char>* ignored) const {
    if (index_->fanout_subjects.empty() || problem_.parts[part].never_crowds) return false;
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    const bool has_holes = !proto.shape.holes.empty();
    const Box gate = shifted(proto.shape.body, pose.at);
    const Part& item = problem_.parts[part];
    for (const std::size_t other : index_->fanout_subjects) {
        if (other == part || absent_[other] || (ignored && (*ignored)[other]) ||
            placement_[other].face == pose.face)
            continue;
        const Part& subject = problem_.parts[other];
        if (!counts_as_crowder(item, subject)) continue;
        if (!has_holes && is_corridor_guest_of(problem_, part, other)) continue;
        if (!has_holes) {
            if (smd_hits_foreign_exit_seat(problem_, item, gate, shapes_[other])) return true;
            continue;
        }
        const Box& body = shapes_[other].body;
        if (!inside(gate, body) && !gap_at_least(gate, body, subject.fanout_need) &&
            detail::beside_escape(shapes_[other].escape, body, gate, problem_.rules.compare_guard))
            return true;
    }
    return false;
}

bool Kernel::crowds(const Part& crowder, const Part& subject) const {
    return counts_as_crowder(crowder, subject);
}

bool Kernel::attempt(const std::vector<Move>& all, std::vector<std::size_t>* blockers, bool keep,
                     const BlockerPolicy* policy) {
    std::vector<Move>& moves = scratch_moves_;
    std::vector<Move>& waiting = scratch_waiting_;
    moves.clear();
    waiting.clear();
    for (const auto& move : all) (absent_.at(move.part) ? waiting : moves).push_back(move);
    std::vector<char>& moved = scratch_moved_;
    struct MovedScope {
        std::vector<char>& flags;
        const std::vector<Move>& list;
        std::size_t count = 0;
        ~MovedScope() {
            for (std::size_t index = 0; index < count; ++index) flags[list[index].part] = 0;
        }
    } moved_scope{moved, moves, 0};
    bool has_reserve = false;
    if (!KernelDetail::validate_attempt_moves(*this, moves, moved, moved_scope.count, has_reserve)) return false;
    if (moves.size() == 1 && !has_reserve)
        return KernelDetail::attempt_single_move(*this, moves.front(), waiting, moved, blockers, keep, policy);
    std::vector<Box>& boxes = scratch_boxes_;
    std::vector<std::size_t>& carried = scratch_carried_;
    carried.clear();
    if (has_reserve) {
        boxes = reserve_boxes_;
        if (!reserves_follow(moves, moved, boxes, carried)) return false;
        for (const auto& move : moves) {
            const ProtoShape& proto = proto_of(move.part, move.pose.face, move.pose.turn);
            if (!proto.shape.courts.empty() || !proto.shape.discs.empty()) {
                if (KernelDetail::shape_courts_clash_in_cells(
                        *this, proto.shape, shifted(proto.shape.court_bound, move.pose.at), move.pose.at,
                        move.pose.face, placement_.size(), &moved, blockers != nullptr, policy))
                    return false;
            }
        }
    }
    bool prefilled = false;
    if (moves.size() > 1 && !has_reserve) {
        if (!KernelDetail::prefill_multi_moves(*this, moves, moved, blockers, policy)) return false;
        prefilled = true;
    }
    note_taps(moves);
    KernelDetail::apply_multi_moves(*this, moves, prefilled, has_reserve, scratch_before_, boxes);
    scratch_blocker_groups_.clear();
    const bool sound = KernelDetail::check_multi_moves(*this, moves, moved, blockers, policy) &&
                       KernelDetail::check_carried_reserves(*this, carried, moved, blockers, policy);
    if (sound && keep && (!blockers || blockers->empty())) {
        ++epoch_;
        mark_nets_dirty(moves);
        carry_waiting(waiting);
        if (checking_) verify();
        return true;
    }
    KernelDetail::rollback_multi_moves(*this, moves, scratch_before_, has_reserve, boxes);
    if (checking_) verify();
    return sound;
}

Probe Kernel::probe(const std::vector<Move>& moves, const BlockerPolicy* policy) {
    Probe result;
    result.placeable = attempt(moves, &result.blockers, false, policy);
    if (!result.placeable) result.blockers.clear();
    sort_unique_ids(result.blockers);
    return result;
}

bool Kernel::move_or_probe(const std::vector<Move>& moves, std::vector<std::size_t>& blockers,
                           const BlockerPolicy* policy) {
    blockers.clear();
    const bool ok = attempt(moves, &blockers, true, policy);
    if (!ok) {
        blockers.clear();
        return false;
    }
    sort_unique_ids(blockers);
    return true;
}

std::optional<Violation> Kernel::rejection(std::size_t part, const Pose& pose) const {
    const Part& item = problem_.parts.at(part);
    if (item.fixed || !field_state_->fields[part].empty()) return Violation{Breach::locked, part, part};
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable)
        return Violation{Breach::locked, part, part};
    fill_shape(part, pose, scratch_shape_);
    return first_breach(part, scratch_shape_, pose, problem_.rules.compare_guard, nullptr);
}

bool Kernel::move(std::size_t part, const Pose& pose) {
    const Part& item = problem_.parts.at(part);
    if (absent_[part] || !field_state_->fields[part].empty()) {
        thread_local std::vector<Move> single_move;
        single_move.assign(1, Move{part, pose});
        return attempt(single_move, nullptr, true);
    }
    if (item.fixed) return false;
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable) return false;
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    if (fast_self_reject(part, proto, pose) || fast_rule_reject(part, proto, pose, nullptr)) return false;
    if (KernelDetail::proto_reserve_blocks(*this, part, proto, pose)) return false;
    if (same_face_courts_clash(part, proto, pose)) return false;
    fill_shape(part, pose, scratch_shape_);
    const Nm guard = problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    if (geometry_breaches(part, scratch_shape_, pose, guard, false, reject, false)) return false;
    note_taps_part(part);
    scratch_moved_[part] = 1;
    const bool broken = rule_breaches(part, scratch_shape_, pose, guard, &scratch_moved_, false, reject, false);
    scratch_moved_[part] = 0;
    if (broken) return false;
    KernelDetail::commit_single_placed(*this, part, pose, false);
    if (checking_) verify();
    return true;
}

}
