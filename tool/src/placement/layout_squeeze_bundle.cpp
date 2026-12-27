#include "layout_squeeze_internal.hpp"

namespace schgen::layout {
namespace squeeze_detail {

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

MoveCheckpoint::MoveCheckpoint(Kernel& kernel, std::vector<Move> orig, bool fast)
    : kernel_(kernel), fast_(fast), orig_(std::move(orig)) {
    if (!fast_) before_ = kernel_.snapshot();
}

void MoveCheckpoint::revert() {
    if (fast_) kernel_.force(orig_);
    else kernel_.restore(*before_);
}

void MoveCheckpoint::refresh(std::vector<Move> orig) {
    if (fast_) orig_ = std::move(orig);
    else before_ = kernel_.snapshot();
}

Squeezer::Squeezer(Kernel& kernel, const SqueezeOptions& options)
    : kernel_(kernel), problem_(kernel.problem()), options_(options), bundles_(bundle(problem_)),
      tap_of_(problem_.parts.size(), std::nullopt), free_tap_(problem_.parts.size(), 0) {
    init_rings();
    init_taps();
}

void Squeezer::init_rings() {
    const std::array<Point, edge_count + 1> dirs{
        Point{0, 0}, inward(Side::north), inward(Side::south), inward(Side::west), inward(Side::east)};
    for (std::size_t index = 0; index < dirs.size(); ++index) {
        rings_[index].near = ring(options_.pitch, options_.part_reach, dirs[index]);
        rings_[index].far = ring(options_.pitch, options_.unit_reach, dirs[index]);
        rings_[index].wide = ring(static_cast<Nm>(constants::wide_pitch.value),
                                  static_cast<Nm>(constants::wide_reach.value), dirs[index]);
    }
    const Nm slide_reach = static_cast<Nm>(constants::wide_reach.value);
    const Nm slide_steps = options_.pitch > 0 ? slide_reach / options_.pitch : 0;
    for (Nm k = 1; k <= slide_steps; ++k) {
        tangent_x_.push_back({k * options_.pitch, 0});
        tangent_x_.push_back({-k * options_.pitch, 0});
        tangent_y_.push_back({0, k * options_.pitch});
        tangent_y_.push_back({0, -k * options_.pitch});
    }
}

void Squeezer::init_taps() {
    std::vector<char> tied(problem_.parts.size(), 0);
    for (const auto& rule : problem_.constraints.pad_gaps) tied[rule.anchor] = tied[rule.member] = 1;
    for (const auto& rule : problem_.constraints.soft_gaps) tied[rule.anchor] = tied[rule.member] = 1;
    for (const auto& rule : problem_.constraints.nearest_gaps) {
        tied[rule.anchor] = 1;
        for (const std::size_t m : rule.members) tied[m] = 1;
    }
    for (const auto& rule : problem_.constraints.face_pairs) tied[rule.first] = tied[rule.second] = 1;
    for (std::size_t i = 0; i < problem_.constraints.taps.size(); ++i) {
        const std::size_t part = problem_.constraints.taps[i].part;
        if (bundles_.units[bundles_.unit_of[part]].size() == 1 && !problem_.parts[part].fixed) {
            tap_of_[part] = i;
            if (!tied[part]) free_tap_[part] = 1;
        }
    }
}

Nm Squeezer::pivot_of(bool along_x) const {
    const Box outline = kernel_.board().outline();
    const auto& core = kernel_.board().module_core;
    if (core) return (along_x ? core->x0 + core->x1 : core->y0 + core->y1) / 2;
    return (along_x ? outline.x0 + outline.x1 : outline.y0 + outline.y1) / 2;
}

std::optional<Side> Squeezer::unit_edge_side(std::size_t unit) const {
    for (const std::size_t member : bundles_.units[unit])
        if (!kernel_.parked(member) && problem_.parts[member].edge)
            return facing(problem_.parts[member], kernel_.placement()[member]);
    return std::nullopt;
}

const std::vector<Point>& Squeezer::effective_offsets(std::size_t unit, const std::vector<Point>& offsets) const {
    const std::optional<Side> edge = unit_edge_side(unit);
    if (!edge) return offsets;
    return (*edge == Side::north || *edge == Side::south) ? tangent_x_ : tangent_y_;
}

bool Squeezer::waiting(std::size_t unit) const {
    const auto& members = bundles_.units[unit];
    return std::all_of(members.begin(), members.end(), [&](std::size_t member) { return kernel_.parked(member); });
}

bool Squeezer::unit_reserve_free(std::size_t unit) const {
    for (const std::size_t member : bundles_.units[unit])
        if (!kernel_.parked(member) && !kernel_.movable_alone(member)) return false;
    return true;
}

std::vector<Move> Squeezer::unit_poses(std::size_t unit) const {
    std::vector<Move> orig;
    orig.reserve(bundles_.units[unit].size());
    for (const std::size_t member : bundles_.units[unit])
        if (!kernel_.parked(member)) orig.push_back({member, kernel_.placement()[member]});
    return orig;
}

void Squeezer::carried_into(std::size_t unit, Point by, std::vector<Move>& out) const {
    out.clear();
    const auto& members = bundles_.units[unit];
    out.reserve(members.size());
    for (const std::size_t member : members) {
        if (kernel_.parked(member)) continue;
        Pose pose = kernel_.placement()[member];
        pose.at = shifted(pose.at, by);
        out.push_back({member, pose});
    }
}

std::vector<Move> Squeezer::carried(std::size_t unit, Point by) const {
    std::vector<Move> moves;
    carried_into(unit, by, moves);
    return moves;
}

void Squeezer::append_corner_moves(std::vector<Move>& moves) const {
    for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
        const Part& item = problem_.parts[part];
        if (!item.corner) continue;
        Pose pose = kernel_.placement()[part];
        pose.at = corner_site(kernel_.board(), *item.corner);
        if (pose != kernel_.placement()[part]) moves.push_back({part, pose});
    }
}

namespace {

class BundleBuilder {
public:
    explicit BundleBuilder(const Problem& problem)
        : problem_(problem), parent_(problem.parts.size()), has_edge_(problem.parts.size(), 0),
          fixed_tethered_(problem.parts.size(), 0) {
        std::iota(parent_.begin(), parent_.end(), std::size_t{0});
        for (std::size_t i = 0; i < problem_.parts.size(); ++i)
            if (problem_.parts[i].edge) has_edge_[i] = 1;
        for (const auto& rule : problem_.constraints.pad_gaps)
            if (rule.sense == Sense::at_most && rule.rigid) {
                if (problem_.parts[rule.anchor].fixed) fixed_tethered_[rule.member] = 1;
                if (problem_.parts[rule.member].fixed) fixed_tethered_[rule.anchor] = 1;
            }
    }

    void join_constraints() {
        const Nm rigid_max = static_cast<Nm>(constants::bundle_rigid_max.value);
        for (const auto& rule : problem_.constraints.pad_gaps)
            if (rule.sense == Sense::at_most && rule.rigid && rule.limit <= rigid_max) join(rule.anchor, rule.member);
        for (const auto& rule : problem_.constraints.nearest_gaps)
            for (const std::size_t member : rule.members) join(rule.anchor, member);
        for (const auto& rule : problem_.constraints.face_pairs)
            if (rule.or_under) join(rule.first, rule.second);
        for (const Net& net : problem_.nets) {
            if (net.category == Category::plane || net.category == Category::power) continue;
            std::optional<std::size_t> iso_hub;
            for (const Pin& pin : net.pins) {
                if (!problem_.parts[pin.part].isolated || problem_.parts[pin.part].fixed) continue;
                if (iso_hub) join(*iso_hub, pin.part);
                else iso_hub = pin.part;
            }
        }
        for (const auto& reserve : problem_.reserves) {
            std::optional<std::size_t> hub;
            for (const std::size_t member : reserve.members) {
                if (problem_.parts[member].fixed) continue;
                if (hub) join(*hub, member);
                else hub = member;
            }
        }
    }

    Bundles finish() {
        const std::size_t count = problem_.parts.size();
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

private:
    std::size_t root(std::size_t part) {
        while (parent_[part] != part) part = parent_[part] = parent_[parent_[part]];
        return part;
    }

    void join(std::size_t first, std::size_t second) {
        if (problem_.parts[first].fixed || problem_.parts[second].fixed) return;
        const std::size_t a = root(first), b = root(second);
        if (a == b) return;
        if (has_edge_[a] && has_edge_[b]) return;
        if ((has_edge_[a] && fixed_tethered_[b]) || (has_edge_[b] && fixed_tethered_[a])) return;
        const std::size_t keep = std::min(a, b), drop = std::max(a, b);
        parent_[drop] = keep;
        has_edge_[keep] = has_edge_[keep] || has_edge_[drop];
        fixed_tethered_[keep] = fixed_tethered_[keep] || fixed_tethered_[drop];
    }

    const Problem& problem_;
    std::vector<std::size_t> parent_;
    std::vector<char> has_edge_;
    std::vector<char> fixed_tethered_;
};

}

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
    squeeze_detail::BundleBuilder builder(problem);
    builder.join_constraints();
    return builder.finish();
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

}
