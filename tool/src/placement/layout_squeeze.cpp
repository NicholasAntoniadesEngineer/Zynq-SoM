#include "schgen/layout_squeeze.hpp"

#include "schgen/layout_arrange.hpp"

#include "schgen/layout_sink.hpp"

#include <algorithm>
#include <map>
#include <cstdlib>
#include <deque>
#include <future>
#include <numeric>
#include <tuple>

namespace schgen::layout {
namespace {

Point inward(Side side) {
    switch (side) {
    case Side::north: return {0, 1};
    case Side::south: return {0, -1};
    case Side::west: return {1, 0};
    case Side::east: break;
    }
    return {-1, 0};
}

Board shrunk(Board board, Side side, Nm step) {
    const Point in = inward(side);
    if (in.x > 0) board.origin.x += step;
    if (in.y > 0) board.origin.y += step;
    if (in.x != 0) board.width -= step;
    else board.height -= step;
    return board;
}


std::vector<Point> ring(Nm pitch, Nm reach, Point in) {
    std::vector<Point> offsets;
    const Nm count = reach / pitch;
    for (Nm column = -count; column <= count; ++column)
        for (Nm row = -count; row <= count; ++row)
            if ((column != 0 || row != 0) && squared(column) + squared(row) <= squared(count))
                offsets.push_back({column * pitch, row * pitch});
    std::sort(offsets.begin(), offsets.end(), [&](Point a, Point b) {
        const Nm far_a = squared(a.x) + squared(a.y), far_b = squared(b.x) + squared(b.y);
        if (far_a != far_b) return far_a < far_b;
        const Nm along_a = a.x * in.x + a.y * in.y, along_b = b.x * in.x + b.y * in.y;
        if (along_a != along_b) return along_a > along_b;
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    });
    return offsets;
}

class Squeezer {
public:
    Squeezer(Kernel& kernel, const SqueezeOptions& options)
        : kernel_(kernel), problem_(kernel.problem()), options_(options), bundles_(bundle(problem_)) {
        const std::array<Point, edge_count + 1> dirs{Point{0, 0}, inward(Side::north), inward(Side::south), inward(Side::west), inward(Side::east)};
        for (std::size_t index = 0; index < dirs.size(); ++index) {
            rings_[index].near = ring(options_.pitch, options_.part_reach, dirs[index]);
            rings_[index].far = ring(options_.pitch, options_.unit_reach, dirs[index]);
            rings_[index].wide = ring(static_cast<Nm>(constants::wide_pitch.value),
                                      static_cast<Nm>(constants::wide_reach.value), dirs[index]);
        }
    }

    SqueezeReport run() {
        if (options_.pitch <= 0 || options_.last_step <= 0 || options_.first_step < options_.last_step ||
            options_.rounds == 0)
            throw LayoutError("layout: squeeze options are not usable");
        if (kernel_.parked_count() > 0) {
            std::string waiting;
            for (std::size_t part = 0; part < problem_.parts.size(); ++part)
                if (kernel_.parked(part)) waiting += " " + problem_.parts[part].reference;
            throw LayoutError("layout: the squeeze needs every part on the board, and these still wait for a seat:" + waiting);
        }
        if (!kernel_.outline_holds()) throw LayoutError("layout: the starting outline loses the module or fixed copper");
        SqueezeReport report;
        report.before = kernel_.board();
        report.routed_before = kernel_.routed_length();
        report.pulled_before = kernel_.pulled_length();
        if (!kernel_.violations().empty()) {
            Attempt repair;
            settled_.assign(bundles_.units.size(), 0);
            repair.kept = settle(repair);
            if (!repair.kept)
                throw LayoutError("layout: the starting placement cannot be made legal: " + repair.blocker);
            report.attempts.push_back(std::move(repair));
        }
        const auto ratio = static_cast<Nm>(constants::step_ratio.value);
        if (!problem_.board.fixed_outline) {
            for (Nm step = options_.first_step; step >= options_.last_step; step /= ratio) {
                bool progress = true;
                while (progress) {
                    progress = false;
                    for (const bool along_x : {true, false}) report.fallen += fall(along_x);
                    for (const bool along_x : {true, false}) {
                        Attempt attempt;
                        attempt.step = step;
                        attempt.scaled = true;
                        attempt.along_x = along_x;
                        attempt.kept = take_scale(attempt);
                        progress = progress || attempt.kept;
                        report.attempts.push_back(std::move(attempt));
                    }
                    for (const Side side : options_.order) {
                        Attempt attempt;
                        attempt.side = side;
                        attempt.step = step;
                        attempt.kept = take_step(attempt);
                        progress = progress || attempt.kept;
                        report.attempts.push_back(std::move(attempt));
                    }
                }
            }
        }
        report.after = kernel_.board();
        report.routed_after = kernel_.routed_length();
        report.pulled_after = kernel_.pulled_length();
        return report;
    }

    bool widen(Side side, Nm by) {
        Attempt attempt;
        attempt.side = side;
        attempt.step = -by;
        return take_step(attempt);
    }

    std::size_t separate(Breach kind) {
        const auto close = [&] {
            std::vector<char> marked(bundles_.units.size(), 0);
            for (const Violation& violation : kernel_.violations())
                if (violation.kind == kind)
                    for (const std::size_t part : {violation.part, violation.other})
                        if (!problem_.parts[part].fixed) marked[bundles_.unit_of[part]] = 1;
            return marked;
        };
        const Point pivot{pivot_of(true), pivot_of(false)};
        const auto centre = [&](std::size_t unit) {
            const Box hull = hull_at(problem_, kernel_.placement(), bundles_.units[unit]);
            return Point{(hull.x0 + hull.x1) / 2 - pivot.x, (hull.y0 + hull.y1) / 2 - pivot.y};
        };
        std::vector<std::size_t> order;
        const std::vector<char> first = close();
        for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit)
            if (first[unit]) order.push_back(unit);
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const Point at_a = centre(a), at_b = centre(b);
            return squared(at_a.x) + squared(at_a.y) > squared(at_b.x) + squared(at_b.y);
        });
        std::size_t moved = 0;
        const auto unit_has = [&](std::size_t unit) {
            for (const std::size_t part : bundles_.units[unit]) {
                if (problem_.parts[part].fixed) continue;
                for (const Violation& violation : kernel_.breaches(part))
                    if (violation.kind == kind) return true;
            }
            return false;
        };
        for (const std::size_t unit : order) {
            if (!unit_has(unit)) continue;
            const Point from = centre(unit);
            const Point out{from.x > 0 ? 1 : from.x < 0 ? -1 : 0, from.y > 0 ? 1 : from.y < 0 ? -1 : 0};
            if (move_unit(unit, ring(options_.pitch, options_.unit_reach, out)) ||
                move_unit(unit, ring(static_cast<Nm>(constants::wide_pitch.value), static_cast<Nm>(constants::wide_reach.value), out)))
                ++moved;
        }
        return moved;
    }

    bool legalise(std::string& blocker) {
        Attempt attempt;
        attempt.scaled = true;
        attempt.step = options_.last_step;
        const bool saved_diagnose = options_.diagnose_blockers;
        options_.diagnose_blockers = true;
        settled_.assign(bundles_.units.size(), 0);
        const bool legal = settle(attempt);
        options_.diagnose_blockers = saved_diagnose;
        blocker = attempt.blocker;
        return legal;
    }

    bool open(Side side, Nm by) {
        if (problem_.board.fixed_outline) return false;
        Attempt attempt;
        attempt.side = side;
        attempt.step = -by;
        const Board board = shrunk(kernel_.board(), attempt.side, attempt.step);
        const Snapshot before = kernel_.snapshot();
        kernel_.set_board(board);
        if (carry_edge(attempt)) return true;
        kernel_.restore(before);
        return false;
    }

private:
    bool take_step(Attempt& attempt) {
        if (problem_.board.fixed_outline) {
            attempt.blocker = "outline is fixed";
            return false;
        }
        const Board board = shrunk(kernel_.board(), attempt.side, attempt.step);
        if (board.width <= 0 || board.height <= 0) {
            attempt.blocker = "the outline has no area left";
            return false;
        }
        const Snapshot before = kernel_.snapshot();
        kernel_.set_board(board);
        const bool kept = carry_edge(attempt) && settle(attempt);
        if (!kept) kernel_.restore(before);
        return kept;
    }

    Nm pivot_of(bool along_x) const {
        const Box outline = kernel_.board().outline();
        const auto& core = kernel_.board().module_core;
        if (core) return (along_x ? core->x0 + core->x1 : core->y0 + core->y1) / 2;
        return (along_x ? outline.x0 + outline.x1 : outline.y0 + outline.y1) / 2;
    }

    std::size_t fall(bool along_x) {
        const Nm pivot = pivot_of(along_x);
        const Side low_side = along_x ? Side::west : Side::north, high_side = along_x ? Side::east : Side::south;
        struct Faller {
            std::size_t unit = 0;
            Nm centre = 0;
        };
        std::vector<Faller> fallers;
        for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit) {
            const auto& members = bundles_.units[unit];
            if (problem_.parts[members.front()].fixed) continue;
            bool held = false;
            Box hull = gate_at(problem_, members.front(), kernel_.placement()[members.front()]);
            for (const std::size_t member : members) {
                const Part& item = problem_.parts[member];
                const Pose& pose = kernel_.placement()[member];
                hull = united(hull, gate_at(problem_, member, pose));
                held = held || (item.edge && (facing(item, pose) == low_side || facing(item, pose) == high_side));
            }
            if (!held) fallers.push_back({unit, along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2});
        }
        std::stable_sort(fallers.begin(), fallers.end(), [&](const Faller& a, const Faller& b) {
            const Nm far_a = a.centre < pivot ? pivot - a.centre : a.centre - pivot;
            const Nm far_b = b.centre < pivot ? pivot - b.centre : b.centre - pivot;
            return far_a < far_b;
        });
        const Nm wire_slack = static_cast<Nm>(constants::fall_wire_slack.value);
        std::size_t moved = 0;
        for (const auto& faller : fallers) {
            const Nm reach = faller.centre < pivot ? pivot - faller.centre : faller.centre - pivot;
            const Nm step = faller.centre < pivot ? options_.pitch : -options_.pitch;
            Nm left = reach / options_.pitch, stride = 1;
            while (stride * 2 <= left) stride *= 2;
            const Nm start_pulled = kernel_.pulled_length();
            const bool fast = unit_reserve_free(faller.unit);
            std::vector<Move> orig;
            std::optional<Snapshot> before;
            if (fast) orig = unit_poses(faller.unit);
            else before = kernel_.snapshot();
            while (stride > 0 && left > 0) {
                if (stride > left) {
                    stride /= 2;
                    continue;
                }
                const Nm by = step * stride;
                if (kernel_.move_many(carried(faller.unit, along_x ? Point{by, 0} : Point{0, by}))) {
                    if (kernel_.pulled_length() <= start_pulled + wire_slack) {
                        moved += static_cast<std::size_t>(stride);
                        left -= stride;
                        if (fast) orig = unit_poses(faller.unit);
                        else before = kernel_.snapshot();
                        continue;
                    }
                    if (fast) kernel_.force(orig);
                    else kernel_.restore(*before);
                }
                stride /= 2;
            }
        }
        return moved;
    }

    bool take_scale(Attempt& attempt) {
        const Board old = kernel_.board();
        const Box outline = old.outline();
        const bool along_x = attempt.along_x;
        const Nm low = along_x ? outline.x0 : outline.y0, high = along_x ? outline.x1 : outline.y1;
        const Nm pivot = pivot_of(along_x);
        const Nm span = std::max(pivot - low, high - pivot);
        if (pivot <= low || pivot >= high) {
            attempt.blocker = "the outline no longer surrounds its centre";
            return false;
        }
        const auto shift_of = [&](Nm coordinate) {
            const Nm distance = coordinate - pivot;
            const Nm reach = distance < 0 ? -distance : distance;
            const Nm moved = reach * attempt.step / span / options_.pitch * options_.pitch;
            return distance < 0 ? moved : -moved;
        };
        const Nm low_shift = shift_of(low), high_shift = shift_of(high);
        if (low_shift == 0 && high_shift == 0) {
            attempt.blocker = "the step is below the search pitch";
            return false;
        }
        Board board = old;
        (along_x ? board.origin.x : board.origin.y) += low_shift;
        (along_x ? board.width : board.height) += high_shift - low_shift;
        const Snapshot before = kernel_.snapshot();
        kernel_.set_board(board);
        bool kept = kernel_.outline_holds();
        if (!kept) attempt.blocker = "fixed copper or the module";
        if (kept) {
            settled_.assign(bundles_.units.size(), 0);
            const Side low_side = along_x ? Side::west : Side::north, high_side = along_x ? Side::east : Side::south;
            std::vector<Move> moves;
            for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit) {
                const auto& members = bundles_.units[unit];
                if (problem_.parts[members.front()].fixed) continue;
                bool at_low = false, at_high = false;
                Box hull = gate_at(problem_, members.front(), kernel_.placement()[members.front()]);
                for (const std::size_t member : members) {
                    const Part& item = problem_.parts[member];
                    const Pose& pose = kernel_.placement()[member];
                    hull = united(hull, gate_at(problem_, member, pose));
                    if (!item.edge) continue;
                    at_low = at_low || facing(item, pose) == low_side;
                    at_high = at_high || facing(item, pose) == high_side;
                }
                if (at_low && at_high) continue;
                if (at_low || at_high) settled_[unit] = 1;
                const Nm centre = along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2;
                const Nm shift = at_low ? low_shift : at_high ? high_shift : shift_of(centre);
                if (shift == 0) continue;
                const std::vector<Move> unit_moves = carried(unit, along_x ? Point{shift, 0} : Point{0, shift});
                moves.insert(moves.end(), unit_moves.begin(), unit_moves.end());
            }
            for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
                const Part& item = problem_.parts[part];
                if (!item.corner) continue;
                Pose pose = kernel_.placement()[part];
                pose.at = corner_site(kernel_.board(), *item.corner);
                if (pose != kernel_.placement()[part]) moves.push_back({part, pose});
            }
            kept = kernel_.force(moves);
            if (!kept) attempt.blocker = "a reserved field cannot follow its parts";
            kept = kept && settle(attempt);
        }
        if (!kept) kernel_.restore(before);
        return kept;
    }

    bool waiting(std::size_t unit) const {
        const auto& members = bundles_.units[unit];
        return std::all_of(members.begin(), members.end(), [&](std::size_t member) { return kernel_.parked(member); });
    }

    std::vector<Move> carried(std::size_t unit, Point by) const {
        std::vector<Move> moves;
        moves.reserve(bundles_.units[unit].size());
        for (const std::size_t member : bundles_.units[unit]) {
            if (kernel_.parked(member)) continue;
            Pose pose = kernel_.placement()[member];
            pose.at = shifted(pose.at, by);
            moves.push_back({member, pose});
        }
        return moves;
    }

    bool carry_edge(Attempt& attempt) {
        if (!kernel_.outline_holds()) {
            attempt.blocker = "fixed copper or the module";
            return false;
        }
        settled_.assign(bundles_.units.size(), 0);
        const Point in = inward(attempt.side);
        const Point by{in.x * attempt.step, in.y * attempt.step};
        std::vector<Move> moves;
        for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
            const Part& item = problem_.parts[part];
            const std::size_t unit = bundles_.unit_of[part];
            if (item.corner) {
                Pose pose = kernel_.placement()[part];
                pose.at = corner_site(kernel_.board(), *item.corner);
                if (pose != kernel_.placement()[part]) moves.push_back({part, pose});
                continue;
            }
            if (!item.edge || facing(item, kernel_.placement()[part]) != attempt.side || settled_[unit]) continue;
            settled_[unit] = 1;
            const std::vector<Move> unit_moves = carried(unit, by);
            moves.insert(moves.end(), unit_moves.begin(), unit_moves.end());
        }
        if (!kernel_.force(moves)) {
            attempt.blocker = "a reserved field cannot follow its edge";
            return false;
        }
        return true;
    }

    bool unit_reserve_free(std::size_t unit) const {
        for (const std::size_t member : bundles_.units[unit])
            if (!kernel_.parked(member) && !kernel_.movable_alone(member)) return false;
        return true;
    }

    std::vector<Move> unit_poses(std::size_t unit) const {
        std::vector<Move> orig;
        orig.reserve(bundles_.units[unit].size());
        for (const std::size_t member : bundles_.units[unit])
            if (!kernel_.parked(member)) orig.push_back({member, kernel_.placement()[member]});
        return orig;
    }

    bool move_part(std::size_t part, const std::vector<Point>& offsets) {
        if (kernel_.parked(part) || problem_.parts[part].fixed) return false;
        const std::size_t limit = static_cast<std::size_t>(constants::relocate_choices.value);
        const Pose from = kernel_.placement()[part];
        const bool fast = kernel_.movable_alone(part);
        std::optional<Snapshot> before;
        if (!fast) before = kernel_.snapshot();
        const auto revert = [&] {
            if (fast) kernel_.force({{part, from}});
            else kernel_.restore(*before);
        };
        std::optional<Pose> best;
        Nm best_pulled = 0;
        std::size_t found = 0;
        bool at_before = true;
        for (const Point by : offsets) {
            Pose pose = from;
            pose.at = shifted(from.at, by);
            if (!kernel_.move(part, pose)) continue;
            at_before = false;
            const Nm pulled = kernel_.pulled_length();
            if (!best || pulled < best_pulled) {
                best = pose;
                best_pulled = pulled;
            }
            if (++found >= limit) break;
            revert();
            at_before = true;
        }
        if (!best) return false;
        if (!at_before && kernel_.placement()[part] == *best) return true;
        if (!at_before) revert();
        return kernel_.move(part, *best);
    }

    bool move_unit(std::size_t unit, const std::vector<Point>& offsets) {
        if (waiting(unit)) return false;
        const std::size_t limit = static_cast<std::size_t>(constants::relocate_choices.value);
        const bool fast = unit_reserve_free(unit);
        std::vector<Move> orig;
        std::optional<Snapshot> before;
        if (fast) orig = unit_poses(unit);
        else before = kernel_.snapshot();
        const auto revert = [&] {
            if (fast) kernel_.force(orig);
            else kernel_.restore(*before);
        };
        std::optional<Point> best, current;
        Nm best_pulled = 0;
        std::size_t found = 0;
        bool at_before = true;
        for (const Point by : offsets) {
            if (!kernel_.move_many(carried(unit, by))) continue;
            at_before = false;
            current = by;
            const Nm pulled = kernel_.pulled_length();
            if (!best || pulled < best_pulled) {
                best = by;
                best_pulled = pulled;
            }
            if (++found >= limit) break;
            revert();
            at_before = true;
        }
        if (!best) return false;
        if (!at_before && current == best) return true;
        if (!at_before) revert();
        return kernel_.move_many(carried(unit, *best));
    }

    std::optional<std::vector<std::size_t>> push_unit(std::size_t unit, const std::vector<Point>& offsets) {
        if (waiting(unit)) return std::nullopt;
        for (const Point by : offsets) {
            const std::vector<Move> moves = carried(unit, by);
            const Probe probe = kernel_.probe(moves);
            if (!probe.placeable) continue;
            if (std::any_of(probe.blockers.begin(), probe.blockers.end(),
                            [&](std::size_t blocker) { return settled_[bundles_.unit_of[blocker]] != 0; }))
                continue;
            if (!kernel_.force(moves)) continue;
            settled_[unit] = 1;
            return probe.blockers;
        }
        return std::nullopt;
    }

    bool eject(std::size_t unit, std::size_t depth, std::vector<char>& busy, const std::vector<Point>& offsets,
               std::size_t& budget) {
        const auto& members = bundles_.units[unit];
        if (waiting(unit) || std::any_of(members.begin(), members.end(), [&](std::size_t part) { return problem_.parts[part].fixed; }))
            return false;
        std::size_t branches = 0;
        std::vector<std::size_t> blockers;
        for (const Point by : offsets) {
            if (budget == 0) return false;
            --budget;
            const std::vector<Move> moves = carried(unit, by);
            if (!kernel_.move_or_probe(moves, blockers)) continue;
            if (blockers.empty()) return true;
            if (depth == 0 || branches == static_cast<std::size_t>(constants::eject_branch.value)) continue;
            std::vector<std::size_t> pushed;
            for (const std::size_t blocker : blockers) pushed.push_back(bundles_.unit_of[blocker]);
            std::sort(pushed.begin(), pushed.end());
            pushed.erase(std::unique(pushed.begin(), pushed.end()), pushed.end());
            if (pushed.size() > static_cast<std::size_t>(constants::eject_width.value) ||
                std::any_of(pushed.begin(), pushed.end(), [&](std::size_t other) { return busy[other] != 0; }))
                continue;
            ++branches;
            const Snapshot before = kernel_.snapshot();
            if (!kernel_.force(moves)) continue;
            busy[unit] = 1;
            bool sound = true;
            for (std::size_t index = 0; sound && index < pushed.size(); ++index)
                sound = eject(pushed[index], depth - 1, busy, offsets, budget);
            busy[unit] = 0;
            for (std::size_t index = 0; sound && index < members.size(); ++index)
                sound = !kernel_.breach(members[index]);
            if (sound) return true;
            kernel_.restore(before);
        }
        return false;
    }

    std::string pinned(std::size_t part, const std::vector<Point>& offsets) {
        const std::size_t unit = bundles_.unit_of[part];
        std::map<std::string, std::size_t> tally;
        for (const Point by : offsets) {
            const std::vector<Move> moves = carried(unit, by);
            const Probe probe = kernel_.probe(moves);
            if (probe.placeable) {
                ++tally[probe.blockers.empty() ? "free" : "free once " + problem_.parts[probe.blockers.front()].reference +
                                                              " moves"];
                continue;
            }
            const Snapshot before = kernel_.snapshot();
            std::string reason = "a reserved field cannot follow";
            if (kernel_.force(moves)) {
                reason = "the cluster as a whole";
                for (const Move& move : moves)
                    if (const auto found = kernel_.breach(move.part)) {
                        const std::size_t other = found->part == move.part ? found->other : found->part;
                        reason = std::string(breach_name(found->kind)) + " against " +
                                 (other != move.part && other < problem_.parts.size() ? problem_.parts[other].reference
                                                                                      : std::string("the board"));
                        break;
                    }
            }
            kernel_.restore(before);
            ++tally[reason];
        }
        std::vector<std::pair<std::size_t, std::string>> ranked;
        for (const auto& [reason, count] : tally) ranked.emplace_back(count, reason);
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        std::string text = "; of " + std::to_string(offsets.size()) + " nearby positions for " +
                           problem_.parts[part].reference + " (cluster of " +
                           std::to_string(bundles_.units[unit].size()) + ")";
        for (std::size_t index = 0; index < ranked.size() && index < static_cast<std::size_t>(constants::pinned_rows.value); ++index)
            text += ", " + std::to_string(ranked[index].first) + " " + ranked[index].second;
        return text;
    }

    std::string named(const Violation& violation) const {
        return problem_.parts[violation.part].reference + " " + breach_name(violation.kind) + " " +
               problem_.parts[violation.other].reference;
    }

    bool settle(Attempt& attempt) {
        const std::size_t slot = attempt.scaled ? std::size_t{0} : static_cast<std::size_t>(attempt.side) + 1;
        const std::vector<Point>& near = rings_[slot].near;
        const std::vector<Point>& far = rings_[slot].far;
        const std::vector<Point>& wide = rings_[slot].wide;
        const auto frees = [&](std::size_t part, const Violation& breach) {
            const std::size_t partner = breach.part == part ? breach.other : breach.part;
            for (const std::size_t mover : {part, partner}) {
                if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
                if (move_unit(bundles_.unit_of[mover], wide) || sink_part(kernel_, mover, wide)) return true;
            }
            for (const std::size_t mover : {part, partner}) {
                if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
                std::vector<char> busy(bundles_.units.size(), 0);
                std::size_t budget = static_cast<std::size_t>(constants::eject_budget.value);
                if (!eject(bundles_.unit_of[mover], static_cast<std::size_t>(constants::eject_depth.value), busy, wide,
                           budget))
                    continue;
                ++attempt.ejected;
                return true;
            }
            if (attempt.step != options_.last_step) return false;
            for (const std::size_t mover : {part, partner}) {
                if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
                if (!rehome(kernel_, bundles_.units[bundles_.unit_of[mover]])) continue;
                ++attempt.rehomed;
                return true;
            }
            return false;
        };
        std::deque<std::size_t> fresh, held;
        std::vector<char> queued(problem_.parts.size(), 0), stuck(problem_.parts.size(), 0);
        const auto enqueue = [&](std::size_t part) {
            if (queued[part] || stuck[part] || problem_.parts[part].fixed) return false;
            queued[part] = 1;
            (settled_[bundles_.unit_of[part]] ? held : fresh).push_back(part);
            return true;
        };
        for (std::size_t round = 0; round < options_.rounds; ++round) {
            const auto found = kernel_.violations();
            if (found.empty()) return true;
            bool any = false;
            for (const auto& violation : found) {
                any = enqueue(violation.part) || any;
                any = enqueue(violation.other) || any;
            }
            if (!any) {
                if (attempt.blocker.empty()) attempt.blocker = named(found.front());
                return false;
            }
            while (!fresh.empty() || !held.empty()) {
                auto& source = fresh.empty() ? held : fresh;
                const std::size_t part = source.front();
                source.pop_front();
                queued[part] = 0;
                const auto breach = kernel_.breach(part);
                if (!breach) continue;
                const std::size_t unit = bundles_.unit_of[part];
                const bool alone = bundles_.units[unit].size() == 1;
                if (move_part(part, alone ? far : near)) {
                    ++attempt.relocated;
                    continue;
                }
                if (sink_part(kernel_, part, far)) {
                    ++attempt.sunk;
                    continue;
                }
                if (!alone && move_unit(unit, far)) {
                    ++attempt.relocated;
                    continue;
                }
                const auto blockers = settled_[unit] ? std::nullopt : push_unit(unit, far);
                if (!blockers && frees(part, *breach)) {
                    ++attempt.freed;
                    continue;
                }
                if (!blockers) {
                    stuck[part] = 1;
                    if (attempt.blocker.empty())
                        attempt.blocker = named(*breach) +
                            (options_.diagnose_blockers && attempt.step == options_.last_step ? pinned(part, wide) : std::string());
                    continue;
                }
                ++attempt.pushed;
                for (const std::size_t blocker : *blockers) enqueue(blocker);
            }
        }
        const auto left = kernel_.violations();
        if (!left.empty() && attempt.blocker.empty()) attempt.blocker = named(left.front());
        return left.empty();
    }

    struct RingSet {
        std::vector<Point> near, far, wide;
    };
    Kernel& kernel_;
    const Problem& problem_;
    SqueezeOptions options_;
    Bundles bundles_;
    std::array<RingSet, edge_count + 1> rings_;
    std::vector<char> settled_;
};

}

Side facing(const Part& part, const Pose& pose) {
    const Point out = turned(part.edge->mouth_on(pose.face), pose.turn);
    if (out.y < 0) return Side::north;
    if (out.y > 0) return Side::south;
    return out.x < 0 ? Side::west : Side::east;
}

const char* side_name(Side side) {
    switch (side) {
    case Side::north: return "north";
    case Side::south: return "south";
    case Side::west: return "west";
    case Side::east: break;
    }
    return "east";
}

Bundles bundle(const Problem& problem) {
    const std::size_t count = problem.parts.size();
    std::vector<std::size_t> parent(count);
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    const auto root = [&](std::size_t part) {
        while (parent[part] != part) part = parent[part] = parent[parent[part]];
        return part;
    };
    const auto join = [&](std::size_t first, std::size_t second) {
        if (problem.parts[first].fixed || problem.parts[second].fixed) return;
        const std::size_t a = root(first), b = root(second);
        if (a != b) parent[std::max(a, b)] = std::min(a, b);
    };
    for (const auto& rule : problem.constraints.pad_gaps)
        if (rule.sense == Sense::at_most && rule.rigid) join(rule.anchor, rule.member);
    for (const auto& rule : problem.constraints.nearest_gaps)
        for (const std::size_t member : rule.members) join(rule.anchor, member);
    for (const auto& rule : problem.constraints.face_pairs)
        if (rule.or_under) join(rule.first, rule.second);
    for (const auto& reserve : problem.reserves) {
        std::optional<std::size_t> hub;
        for (const std::size_t member : reserve.members) {
            if (problem.parts[member].fixed) continue;
            if (hub) join(*hub, member);
            else hub = member;
        }
    }
    Bundles bundles;
    bundles.unit_of.assign(count, 0);
    for (std::size_t part = 0; part < count; ++part) {
        const std::size_t lead = root(part);
        if (lead == part) {
            bundles.unit_of[part] = bundles.units.size();
            bundles.units.emplace_back();
        }
        bundles.unit_of[part] = bundles.unit_of[lead];
        bundles.units[bundles.unit_of[part]].push_back(part);
    }
    return bundles;
}

SqueezeOptions default_squeeze() {
    SqueezeOptions options;
    options.pitch = static_cast<Nm>(constants::search_pitch.value);
    options.part_reach = static_cast<Nm>(constants::part_reach.value);
    options.unit_reach = static_cast<Nm>(constants::unit_reach.value);
    options.first_step = static_cast<Nm>(constants::first_step.value);
    options.last_step = static_cast<Nm>(constants::last_step.value);
    options.rounds = static_cast<std::size_t>(constants::settle_rounds.value);
    options.workers = static_cast<std::size_t>(constants::squeeze_workers.value);
    return options;
}

SqueezeReport squeeze(Kernel& kernel, const SqueezeOptions& options) { return Squeezer(kernel, options).run(); }

bool widen(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by) {
    return Squeezer(kernel, options).widen(side, by);
}

std::size_t separate(Kernel& kernel, const SqueezeOptions& options, Breach kind) { return Squeezer(kernel, options).separate(kind); }

bool legalise(Kernel& kernel, const SqueezeOptions& options, std::string& blocker) {
    return Squeezer(kernel, options).legalise(blocker);
}

bool open_side(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by) {
    return Squeezer(kernel, options).open(side, by);
}

SqueezeReport squeeze_best(Kernel& kernel, const SqueezeOptions& options) {
    (void)kernel.routed_length();
    const Snapshot start = kernel.snapshot();
    const auto area = [](const SqueezeReport& report) {
        return to_mm(report.after.width) * to_mm(report.after.height);
    };
    std::vector<SqueezeOptions> variants;
    variants.reserve(edge_count * 2);
    for (std::size_t first = 0; first < edge_count; ++first)
        for (const bool backwards : {false, true}) {
            SqueezeOptions variant = options;
            variant.diagnose_blockers = false;
            variant.workers = 1;
            for (std::size_t index = 0; index < edge_count; ++index)
                variant.order[index] =
                    options.order[(backwards ? first + edge_count - index : first + index) % edge_count];
            variants.push_back(variant);
        }
    const std::size_t max_workers = std::max<std::size_t>(
        1, options.workers > 0 ? options.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    const std::size_t patience = static_cast<std::size_t>(constants::order_patience.value);
    std::optional<SqueezeReport> best;
    Snapshot kept = start;
    std::vector<double> tried;
    std::size_t idle = 0;
    struct TrialOutcome {
        SqueezeReport report;
        Snapshot state;
    };
    for (std::size_t cursor = 0; cursor < variants.size() && idle < patience;) {
        const std::size_t needed = best ? patience - idle : patience + 1;
        const std::size_t batch = std::min({max_workers, variants.size() - cursor, needed});
        std::vector<TrialOutcome> outcomes;
        if (batch == 1) {
            kernel.restore(start);
            SqueezeReport report = squeeze(kernel, variants[cursor]);
            outcomes.push_back({std::move(report), kernel.snapshot()});
        } else {
            kernel.restore(start);
            std::vector<std::future<TrialOutcome>> futures;
            futures.reserve(batch);
            for (std::size_t j = 0; j < batch; ++j) {
                Kernel worker(kernel);
                const SqueezeOptions variant = variants[cursor + j];
                futures.push_back(std::async(std::launch::async, [w = std::move(worker), variant]() mutable -> TrialOutcome {
                    SqueezeReport report = squeeze(w, variant);
                    return {std::move(report), w.snapshot()};
                }));
            }
            outcomes.reserve(batch);
            for (auto& fut : futures) outcomes.push_back(fut.get());
        }
        for (std::size_t j = 0; j < outcomes.size() && idle < patience; ++j) {
            SqueezeReport& report = outcomes[j].report;
            tried.push_back(area(report));
            const bool better = !best ||
                                std::make_tuple(area(report), report.pulled_after, report.routed_after) <
                                    std::make_tuple(area(*best), best->pulled_after, best->routed_after);
            idle = better ? 0 : idle + 1;
            if (!better) continue;
            best = std::move(report);
            kept = std::move(outcomes[j].state);
        }
        cursor += batch;
    }
    kernel.restore(kept);
    best->tried = std::move(tried);
    return *best;
}

}
