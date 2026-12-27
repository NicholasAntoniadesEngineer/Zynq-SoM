#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

void restore_epochs_and_states(const Snapshot& snapshot, std::size_t part_count,
                               std::shared_ptr<const FieldState>& field_state, std::uint64_t& field_version,
                               std::uint64_t& next_field_version, std::shared_ptr<const std::vector<Nm>>& pad_limits,
                               std::uint64_t& pad_limit_version, std::uint64_t& next_pad_limit_version) {
    if (snapshot.field_epoch != field_version) {
        if (snapshot.field_state) {
            field_state = snapshot.field_state;
        } else {
            auto empty_state = std::make_shared<FieldState>();
            empty_state->fields.resize(part_count);
            empty_state->freed.resize(part_count);
            field_state = std::move(empty_state);
        }
        field_version = snapshot.field_epoch != 0 ? snapshot.field_epoch : next_field_version++;
    }
    if (snapshot.pad_limit_epoch != pad_limit_version) {
        pad_limits = snapshot.pad_limits;
        pad_limit_version = snapshot.pad_limit_epoch != 0 ? snapshot.pad_limit_epoch : next_pad_limit_version++;
    }
}

}

namespace detail {

bool owns_reserve(const FieldState& state, std::size_t reserve, std::size_t part) {
    const auto& fields = state.fields[part];
    return std::find(fields.begin(), fields.end(), reserve) != fields.end();
}

bool owns_pour_reserve(const Problem& problem, const FieldState& state, std::size_t part) {
    for (const std::size_t reserve : state.fields[part]) {
        const std::optional<PourRule>& pour = problem.reserves[reserve].pour;
        if (pour && pour->owner == part) return true;
    }
    return false;
}

bool part_taps_member(const Problem& problem, const std::vector<std::size_t>& tap_rules, std::size_t part,
                      const Reserve& field) {
    for (const std::size_t index : tap_rules) {
        const Tap& rule = problem.constraints.taps[index];
        if (rule.part != part) continue;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins)
            if (!problem.parts[pin.part].module &&
                std::find(field.members.begin(), field.members.end(), pin.part) != field.members.end())
                return true;
    }
    return false;
}

bool reserve_blocks_part(const Problem& problem, const FieldState& state, const std::vector<char>& reserve_guest,
                         std::size_t reserve, std::size_t part, Face face, bool has_holes) {
    if (owns_reserve(state, reserve, part)) return false;
    const Reserve& spec = problem.reserves[reserve];
    const bool faced = face == Face::top ? spec.top : spec.bottom;
    if (!faced && !has_holes) return false;
    const auto& part_freed = state.freed[part];
    if (std::find(part_freed.begin(), part_freed.end(), reserve) != part_freed.end()) return false;
    const bool guest = reserve_guest[reserve * problem.parts.size() + part] != 0;
    return !(guest && !has_holes);
}

}

void KernelDetail::commit_single_placed(Kernel& kernel, std::size_t part, const Pose& pose, bool was_absent) {
    if (!was_absent) kernel.remove(part);
    kernel.placement_[part] = pose;
    std::swap(kernel.shapes_[part], kernel.scratch_shape_);
    kernel.insert(part);
    if (was_absent) kernel.absent_[part] = 0;
    ++kernel.epoch_;
    kernel.mark_nets_dirty_part(part);
}

bool KernelDetail::check_single_reserve_follow(const Kernel& kernel, std::size_t reserve,
                                               const std::vector<Move>& moves, std::vector<Box>& boxes) {
    const std::optional<PourRule>& pour = kernel.problem_.reserves[reserve].pour;
    std::optional<Turn> swing;
    std::optional<Pose> owner;
    Point from{}, to{};
    bool flips = false;
    for (const auto& move : moves) {
        if (!kernel.owns(reserve, move.part)) continue;
        const Pose& before = kernel.placement_[move.part];
        if (move.pose.face != before.face) {
            if (!pour) return false;
            if (pour->owner == move.part) owner = move.pose;
            flips = true;
            continue;
        }
        if (flips) return false;
        const Turn turn = static_cast<Turn>(
            (static_cast<int>(move.pose.turn) + turn_count - static_cast<int>(before.turn)) % turn_count);
        if (pour && pour->owner == move.part) owner = move.pose;
        if (!swing) {
            swing = turn;
            from = before.at;
            to = move.pose.at;
            continue;
        }
        const Point arm{before.at.x - from.x, before.at.y - from.y};
        if (turn != *swing || shifted(to, turned(arm, *swing)) != move.pose.at) return false;
    }
    if (pour) {
        if (!owner || (flips && swing)) return false;
        boxes[reserve] = pour_box(*pour, *owner, kernel.board_);
    } else {
        if (*swing != Turn::none) return false;
        boxes[reserve] = shifted(boxes[reserve], Point{to.x - from.x, to.y - from.y});
    }
    return true;
}

void Kernel::restore(const Snapshot& snapshot) {
    ++epoch_;
    const bool same_outline = board_.outline() == snapshot.board.outline();
    const bool had_body = board_.module_body.has_value();
    board_ = snapshot.board;
    if (had_body != board_.module_body.has_value())
        proto_cache_ = std::make_shared<ProtoCache>(placement_.size() * 2 * static_cast<std::size_t>(turn_count));
    if (reserve_boxes_ != snapshot.reserves) reserve_boxes_ = snapshot.reserves;
    restore_epochs_and_states(snapshot, placement_.size(), field_state_, field_version_, next_field_version_,
                              pad_limits_, pad_limit_version_, next_pad_limit_version_);
    const bool has_absent_delta = !snapshot.absent.empty() && snapshot.absent != absent_;
    if (has_absent_delta && !same_outline) {
        placement_ = snapshot.placement;
        absent_ = snapshot.absent;
        rebuild();
        if (checking_) verify();
        return;
    }
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        const bool was_absent = absent_[part] != 0;
        const bool now_absent = !snapshot.absent.empty() ? (snapshot.absent[part] != 0) : was_absent;
        const bool pose_changed = placement_[part] != snapshot.placement[part];
        if (!was_absent && now_absent) {
            remove(part);
            absent_[part] = 1;
            if (pose_changed) {
                placement_[part] = snapshot.placement[part];
                fill_shape(part, placement_[part], shapes_[part]);
            }
            mark_nets_dirty_part(part);
        } else if (was_absent && !now_absent) {
            if (pose_changed) {
                placement_[part] = snapshot.placement[part];
                fill_shape(part, placement_[part], shapes_[part]);
            }
            absent_[part] = 0;
            insert(part);
            mark_nets_dirty_part(part);
        } else if (!was_absent && !now_absent && pose_changed) {
            place(part, snapshot.placement[part]);
            mark_nets_dirty_part(part);
        } else if (pose_changed) {
            placement_[part] = snapshot.placement[part];
            fill_shape(part, placement_[part], shapes_[part]);
        }
    }
    ++epoch_;
    if (checking_) verify();
}

bool Kernel::set_derived_hold(std::size_t index, Nm limit) {
    if (index >= problem_.constraints.pad_gaps.size()) return false;
    const PadGap& rule = problem_.constraints.pad_gaps[index];
    if (!rule.derived || !rule.rigid || rule.sense != Sense::at_most || limit < rule.limit) return false;
    if (pad_gap_limit(index) == limit) return true;
    std::shared_ptr<std::vector<Nm>> next;
    if (pad_limits_) {
        next = std::make_shared<std::vector<Nm>>(*pad_limits_);
    } else {
        next = std::make_shared<std::vector<Nm>>();
        next->reserve(problem_.constraints.pad_gaps.size());
        for (const PadGap& item : problem_.constraints.pad_gaps) next->push_back(item.limit);
    }
    (*next)[index] = limit;
    pad_limits_ = std::move(next);
    pad_limit_version_ = next_pad_limit_version_++;
    ++epoch_;
    return true;
}

void Kernel::park(std::size_t part) {
    ++epoch_;
    const Part& item = problem_.parts.at(part);
    if (item.fixed || !field_state_->fields[part].empty())
        throw LayoutError("layout: " + item.reference + " is fixed or field-bound and cannot be taken off the board");
    if (absent_[part]) return;
    remove(part);
    absent_[part] = 1;
    mark_nets_dirty_part(part);
    ++epoch_;
    if (checking_) verify();
}

std::size_t Kernel::parked_count() const {
    return static_cast<std::size_t>(std::count_if(absent_.begin(), absent_.end(), [](char flag) { return flag != 0; }));
}

std::optional<Violation> Kernel::seat_rejection(std::size_t part, const Pose& pose) const {
    const Part& item = problem_.parts.at(part);
    if (!absent_[part]) throw LayoutError("layout: " + item.reference + " is already on the board");
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable)
        return Violation{Breach::locked, part, part};
    fill_shape(part, pose, scratch_shape_);
    return first_breach(part, scratch_shape_, pose, problem_.rules.compare_guard, nullptr);
}

bool Kernel::seat(std::size_t part, const Pose& pose) {
    const Part& item = problem_.parts.at(part);
    if (!absent_[part]) throw LayoutError("layout: " + item.reference + " is already on the board");
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable) return false;
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    if (fast_self_reject(part, proto, pose) || fast_rule_reject(part, proto, pose, nullptr) ||
        KernelDetail::proto_reserve_blocks(*this, part, proto, pose) ||
        same_face_courts_clash(part, proto, pose))
        return false;
    fill_shape(part, pose, scratch_shape_);
    const Nm guard = problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    if (geometry_breaches(part, scratch_shape_, pose, guard, false, reject, false)) return false;
    if (rule_breaches(part, scratch_shape_, pose, guard, nullptr, false, reject, false)) return false;
    KernelDetail::commit_single_placed(*this, part, pose, true);
    if (checking_) verify();
    return true;
}

bool Kernel::seat_together(const std::vector<Move>& moves) {
    ++epoch_;
    std::vector<char> moved(placement_.size(), 0);
    for (const auto& move : moves) {
        const Part& item = problem_.parts.at(move.part);
        if (!absent_[move.part]) throw LayoutError("layout: " + item.reference + " is already on the board");
        if (moved[move.part]) return false;
        if (move.pose.face != placement_[move.part].face && !problem_.footprints[item.footprint].flippable) return false;
        moved[move.part] = 1;
    }
    note_taps(moves);
    std::vector<Pose> before;
    before.reserve(moves.size());
    for (const auto& move : moves) {
        before.push_back(placement_[move.part]);
        placement_[move.part] = move.pose;
        fill_shape(move.part, move.pose, shapes_[move.part]);
        insert(move.part);
        absent_[move.part] = 0;
    }
    bool sound = true;
    const Nm guard = problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    for (std::size_t index = 0; sound && index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        if (geometry_breaches(part, shapes_[part], placement_[part], guard, false, reject, false) ||
            rule_breaches(part, shapes_[part], placement_[part], guard, &moved, false, reject, false))
            sound = false;
    }
    if (sound) {
        mark_nets_dirty(moves);
        ++epoch_;
        if (checking_) verify();
        return true;
    }
    for (std::size_t index = 0; index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        remove(part);
        absent_[part] = 1;
        placement_[part] = before[index];
        fill_shape(part, before[index], shapes_[part]);
    }
    return false;
}

bool Kernel::covers_via_sites(std::size_t part) const {
    if (absent_[part]) return false;
    for (const std::size_t owner : index_->via_owners)
        if (owner != part && !absent_[owner] && via_blocked(shapes_[owner], shapes_[part])) return true;
    return false;
}

void Kernel::place(std::size_t part, const Pose& pose) {
    ++epoch_;
    remove(part);
    placement_[part] = pose;
    fill_shape(part, pose, shapes_[part]);
    insert(part);
    ++epoch_;
}

bool Kernel::release(std::size_t part) {
    if (detail::owns_pour_reserve(problem_, *field_state_, part)) return false;
    if (!field_state_->fields[part].empty()) {
        auto next = std::make_shared<FieldState>(*field_state_);
        next->freed[part].insert(next->freed[part].end(), next->fields[part].begin(), next->fields[part].end());
        next->fields[part].clear();
        field_state_ = std::move(next);
        field_version_ = next_field_version_++;
    }
    return true;
}

bool Kernel::free_field(std::size_t owner) {
    std::vector<std::pair<std::size_t, std::size_t>> holders;
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (!pour || pour->owner != owner) continue;
        for (const std::size_t member : problem_.reserves[reserve].members) {
            if (member == owner || !owns(reserve, member)) continue;
            if (!releasable(member)) return false;
            holders.emplace_back(member, reserve);
        }
    }
    if (!holders.empty()) {
        auto next = std::make_shared<FieldState>(*field_state_);
        for (const auto& [member, reserve] : holders) {
            auto& fields = next->fields[member];
            fields.erase(std::find(fields.begin(), fields.end(), reserve));
            next->freed[member].push_back(reserve);
        }
        field_state_ = std::move(next);
        field_version_ = next_field_version_++;
    }
    return true;
}

bool Kernel::releasable(std::size_t part) const {
    return !problem_.parts[part].fixed && !detail::owns_pour_reserve(problem_, *field_state_, part);
}

bool Kernel::owns(std::size_t reserve, std::size_t part) const {
    return detail::owns_reserve(*field_state_, reserve, part);
}

void Kernel::set_board(const Board& board) {
    const bool had_body = board_.module_body.has_value();
    board_ = board;
    if (had_body != board_.module_body.has_value())
        proto_cache_ = std::make_shared<ProtoCache>(placement_.size() * 2 * static_cast<std::size_t>(turn_count));
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (pour) reserve_boxes_[reserve] = pour_box(*pour, placement_[pour->owner], board_);
    }
}

bool Kernel::outline_holds() const {
    const Box outline = board_.outline();
    if (board_.module_core && !inside(*board_.module_core, outline)) return false;
    if (board_.module_body && !inside(*board_.module_body, outline)) return false;
    const Box copper = grown(outline, -problem_.rules.edge_clearance);
    return std::all_of(problem_.obstacles.begin(), problem_.obstacles.end(),
                       [&](const Obstacle& obstacle) { return inside(obstacle.box, copper); });
}

bool Kernel::reserves_follow(const std::vector<Move>& moves, const std::vector<char>& moved, std::vector<Box>& boxes,
                             std::vector<std::size_t>& carried) const {
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const auto& members = problem_.reserves[reserve].members;
        const auto count = static_cast<std::size_t>(std::count_if(members.begin(), members.end(),
            [&](std::size_t member) { return moved[member] != 0 && owns(reserve, member); }));
        const auto held = static_cast<std::size_t>(std::count_if(members.begin(), members.end(),
            [&](std::size_t member) { return owns(reserve, member); }));
        if (count == 0) continue;
        if (count != held) return false;
        if (!KernelDetail::check_single_reserve_follow(*this, reserve, moves, boxes)) return false;
        carried.push_back(reserve);
    }
    return true;
}

std::vector<Move> Kernel::waiting_moves(const std::vector<Move>& moves, std::vector<Move>& on_board) const {
    std::vector<Move> waiting;
    for (const auto& move : moves) (absent_.at(move.part) ? waiting : on_board).push_back(move);
    return waiting;
}

void Kernel::carry_waiting(const std::vector<Move>& waiting) {
    ++epoch_;
    for (const auto& move : waiting) {
        placement_[move.part] = move.pose;
        fill_shape(move.part, move.pose, shapes_[move.part]);
    }
    ++epoch_;
}

bool Kernel::force(const std::vector<Move>& all) {
    if (all.size() == 1) {
        const std::size_t part = all.front().part;
        if (!absent_.at(part) && field_state_->fields[part].empty()) {
            place(part, all.front().pose);
            mark_nets_dirty_part(part);
            ++epoch_;
            if (checking_) verify();
            return true;
        }
    }
    std::vector<Move>& moves = scratch_moves_;
    std::vector<Move>& waiting = scratch_waiting_;
    moves.clear();
    waiting.clear();
    for (const auto& move : all) (absent_.at(move.part) ? waiting : moves).push_back(move);
    bool has_reserve = false;
    for (const auto& move : moves)
        if (!field_state_->fields.at(move.part).empty()) has_reserve = true;
    std::vector<Box>& boxes = scratch_boxes_;
    if (has_reserve) {
        std::vector<char>& moved = scratch_moved_;
        for (const auto& move : moves) moved[move.part] = 1;
        boxes = reserve_boxes_;
        scratch_carried_.clear();
        const bool ok = reserves_follow(moves, moved, boxes, scratch_carried_);
        for (const auto& move : moves) moved[move.part] = 0;
        if (!ok) return false;
    }
    for (const auto& move : moves) place(move.part, move.pose);
    if (has_reserve) std::swap(reserve_boxes_, boxes);
    if (moves.size() == 1) mark_nets_dirty_part(moves.front().part);
    else if (!moves.empty()) mark_nets_dirty(moves);
    carry_waiting(waiting);
    ++epoch_;
    if (checking_) verify();
    return true;
}

}
