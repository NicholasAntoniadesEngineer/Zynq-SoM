#include "schgen/layout_construct.hpp"

#include "schgen/layout_sink.hpp"
#include "schgen/roles.hpp"
#include "schgen/rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <tuple>

namespace schgen::layout {

namespace {

inline constexpr std::size_t cause_rows = 4;
constexpr NamedConstant construct_top_k{"construct_top_k", 512, "seats", "policy",
    "top-ranked seats partitioned first by seats_of and cached for backtracking cluster search"};

struct Candidate {
    Pose pose;
    Nm gap = 0;
    std::size_t rank = 0;
    std::size_t seq = 0;
};

struct PoseKey {
    bool parked = false;
    Nm x = 0;
    Nm y = 0;
    int turn = 0;
    int face = 0;
    bool operator<(const PoseKey& other) const {
        return std::tie(parked, x, y, turn, face) <
               std::tie(other.parked, other.x, other.y, other.turn, other.face);
    }
};

struct LocalLoopRef {
    bool active = false;
    std::vector<std::size_t> pads0;
    std::vector<std::size_t> pads1;
    std::vector<Point> ic0;
    std::vector<Point> ic1;
};

struct PartLocal {
    Box gate{};
    bool has_pads = false;
    Box pad_hull{};
    std::vector<Box> court_boxes;
    std::vector<std::vector<Box>> active_boxes;
    std::vector<std::vector<Box>> bound_boxes;
    bool has_loop = false;
    Point loop_p0{};
    Point loop_p1{};
};

std::vector<Box> placed_court_boxes(const Problem& problem, std::size_t part, const Pose& pose) {
    std::vector<Box> boxes;
    const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    boxes.reserve(var.court_boxes.size());
    for (const Box& box : var.court_boxes) boxes.push_back(placed(box, pose.at, pose.turn));
    return boxes;
}

bool overlaps_court_boxes(const std::vector<Box>& fixed_boxes, const std::vector<Box>& local_boxes, Point at) {
    for (const Box& fixed_box : fixed_boxes)
        for (const Box& local : local_boxes)
            if (overlaps(fixed_box, shifted(local, at))) return true;
    return false;
}

std::vector<Box> placed_name_boxes(const Problem& problem, std::size_t part, const Pose& pose,
                                   const std::vector<std::size_t>& names) {
    const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::vector<Box> boxes;
    if (names.empty()) {
        boxes.reserve(var.name_boxes.size());
        for (const Box& box : var.name_boxes) boxes.push_back(placed(box, pose.at, pose.turn));
    } else {
        boxes.reserve(names.size());
        for (const std::size_t name : names) boxes.push_back(placed(var.name_boxes[name], pose.at, pose.turn));
    }
    return boxes;
}

Nm fast_squared_gap(const std::vector<Box>& anchor_boxes, const std::vector<Box>& local_member_boxes, Point at) {
    Nm best = std::numeric_limits<Nm>::max();
    for (const Box& first : anchor_boxes)
        for (const Box& local : local_member_boxes)
            best = std::min(best, squared_gap(first, shifted(local, at)));
    return best;
}

Nm squared_to_length(Nm sq) {
    if (sq == std::numeric_limits<Nm>::max()) return sq;
    if (sq == 0) return 1;
    return static_cast<Nm>(std::ceil(std::sqrt(static_cast<double>(sq)))) + 1;
}

Box under_region_box(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose) {
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    return body ? *board.module_body : gate_at(problem, owner, owner_pose);
}

bool box_in_under_region(const Box& cap, const Box& region, Nm margin) {
    return std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > margin &&
           std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > margin;
}

bool segment_hits_box(Point a, Point b, const Box& box) {
    const Nm dx = b.x - a.x;
    const Nm dy = b.y - a.y;
    double t0 = 0.0;
    double t1 = 1.0;
    const auto clip = [&](Nm p, Nm q) {
        if (p == 0) return q > 0;
        const double r = static_cast<double>(q) / static_cast<double>(p);
        if (p < 0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    return clip(-dx, a.x - box.x0) && clip(dx, box.x1 - a.x) &&
           clip(-dy, a.y - box.y0) && clip(dy, box.y1 - a.y) && t0 < t1;
}

std::size_t count_corridors_box(const Box& gate, const std::vector<SwCorridor>& corridors) {
    std::size_t blocked = 0;
    for (const SwCorridor& corridor : corridors)
        if (segment_hits_box(corridor.from, corridor.to, grown(gate, corridor.half_width))) ++blocked;
    return blocked;
}

int orient_point(Point origin, Point a, Point b) {
    const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                           static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
    return cross > 0 ? 1 : cross < 0 ? -1 : 0;
}

bool point_on_segment(Point a, Point b, Point p) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

bool segments_hit_pts(Point a, Point b, Point c, Point d) {
    if (a == c || a == d || b == c || b == d) return false;
    const int o1 = orient_point(a, b, c), o2 = orient_point(a, b, d);
    const int o3 = orient_point(c, d, a), o4 = orient_point(c, d, b);
    if (o1 != o2 && o3 != o4) return true;
    return (o1 == 0 && point_on_segment(a, b, c)) || (o2 == 0 && point_on_segment(a, b, d)) ||
           (o3 == 0 && point_on_segment(c, d, a)) || (o4 == 0 && point_on_segment(c, d, b));
}

LocalLoopRef build_local_loop_ref(const Kernel& kernel, std::size_t part) {
    LocalLoopRef ref;
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    int net0 = no_net, net1 = no_net;
    if (subject.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : subject.pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        if (sig_nets.size() != 2) return ref;
        net0 = sig_nets[0];
        net1 = sig_nets[1];
    } else if (subject.part_class == PartClass::capacitor || subject.part_class == PartClass::resistor) {
        if (subject.pad_nets.size() != 2) return ref;
        net0 = subject.pad_nets[0];
        net1 = subject.pad_nets[1];
        if (net0 == no_net || net1 == no_net || net0 == net1) return ref;
        if (problem.nets[static_cast<std::size_t>(net0)].category != Category::signal ||
            problem.nets[static_cast<std::size_t>(net1)].category != Category::signal)
            return ref;
    } else {
        return ref;
    }
    const Net& first_net = problem.nets[static_cast<std::size_t>(net0)];
    const Net& second_net = problem.nets[static_cast<std::size_t>(net1)];
    std::vector<std::size_t> shared_ics;
    for (const Pin& pin : first_net.pins) {
        const std::size_t ic = pin.part;
        if (ic == part || kernel.parked(ic) || problem.parts[ic].part_class != PartClass::integrated_circuit ||
            problem.parts[ic].fanout_pins <= 2)
            continue;
        if (std::find(shared_ics.begin(), shared_ics.end(), ic) != shared_ics.end()) continue;
        if (std::any_of(second_net.pins.begin(), second_net.pins.end(), [&](const Pin& p) { return p.part == ic; }))
            shared_ics.push_back(ic);
    }
    if (shared_ics.empty()) return ref;
    std::size_t chosen = shared_ics.front();
    if (part < problem.ownership.size() && problem.ownership[part].owner &&
        std::find(shared_ics.begin(), shared_ics.end(), *problem.ownership[part].owner) != shared_ics.end())
        chosen = *problem.ownership[part].owner;
    for (std::size_t pad = 0; pad < subject.pad_nets.size(); ++pad) {
        if (subject.pad_nets[pad] == net0) ref.pads0.push_back(pad);
        if (subject.pad_nets[pad] == net1) ref.pads1.push_back(pad);
    }
    const Pose& ic_pose = kernel.placement()[chosen];
    const Variant& ic_var = problem.footprints[problem.parts[chosen].footprint].on(ic_pose.face);
    for (const Pin& pin : first_net.pins)
        if (pin.part == chosen) ref.ic0.push_back(placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn));
    for (const Pin& pin : second_net.pins)
        if (pin.part == chosen) ref.ic1.push_back(placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn));
    ref.active = !ref.ic0.empty() && !ref.ic1.empty();
    return ref;
}

std::size_t local_loop_crosses_fast(const LocalLoopRef& ref, const PartLocal& loc, Point at) {
    if (!loc.has_loop) return 0;
    const Point p0 = shifted(loc.loop_p0, at);
    const Point p1 = shifted(loc.loop_p1, at);
    const auto nearest_ic = [](const std::vector<Point>& sites, Point from_pt) {
        Point best = sites.front();
        __int128 best_d = std::numeric_limits<__int128>::max();
        for (const Point& c : sites) {
            const __int128 dx = static_cast<__int128>(c.x - from_pt.x);
            const __int128 dy = static_cast<__int128>(c.y - from_pt.y);
            const __int128 d = dx * dx + dy * dy;
            if (d < best_d) {
                best_d = d;
                best = c;
            }
        }
        return best;
    };
    return segments_hit_pts(p0, nearest_ic(ref.ic0, p0), p1, nearest_ic(ref.ic1, p1)) ? 1 : 0;
}

std::vector<const PadGap*> owner_rules(const Problem& problem, std::size_t part) {
    std::vector<const PadGap*> out;
    if (part >= problem.ownership.size() || !problem.ownership[part].owner) return out;
    for (const auto& rule : problem.constraints.soft_gaps)
        if (rule.member == part && rule.anchor == *problem.ownership[part].owner) out.push_back(&rule);
    return out;
}

const PadGap* owner_rule(const Problem& problem, std::size_t part) {
    const std::vector<const PadGap*> rules = owner_rules(problem, part);
    return rules.empty() ? nullptr : rules.front();
}

bool eligible(const Kernel& kernel, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& item = problem.parts[part];
    if (item.fixed || item.connector || item.module || item.corner || item.edge) return false;
    if (!kernel.releasable(part)) return false;
    if (problem.ownership.empty() || !problem.ownership[part].owner) return false;
    return owner_rule(problem, part) != nullptr;
}

std::size_t depth_of(const Problem& problem, const std::vector<char>& taken, std::size_t part) {
    std::size_t depth = 0;
    std::size_t at = part;
    while (problem.ownership[at].owner && taken[*problem.ownership[at].owner] && depth < problem.parts.size()) {
        at = *problem.ownership[at].owner;
        ++depth;
    }
    return depth;
}

bool movable_root(const Kernel& kernel, std::size_t part) {
    const Part& item = kernel.problem().parts[part];
    return !(item.fixed || item.connector || item.module || item.corner || item.edge);
}

}

std::vector<char> owned_under(const Problem& problem, std::size_t owner) {
    std::vector<char> under(problem.parts.size(), 0);
    if (problem.ownership.empty()) return under;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        std::size_t at = part;
        for (std::size_t depth = 0; problem.ownership[at].owner && depth < problem.parts.size(); ++depth) {
            at = *problem.ownership[at].owner;
            if (at == owner) {
                under[part] = 1;
                break;
            }
        }
    }
    return under;
}

std::size_t park_owned(Kernel& kernel, const std::vector<char>& only) {
    std::size_t parked = 0;
    for (std::size_t part = 0; part < only.size(); ++part) {
        if (!only[part] || kernel.parked(part) || !eligible(kernel, part)) continue;
        if (!kernel.movable_alone(part) && !kernel.release(part)) continue;
        kernel.park(part);
        ++parked;
    }
    return parked;
}

ConstructReport construct_owned(Kernel& kernel, Nm pitch, Nm reach, bool arrange, const std::vector<char>* only) {
    const Problem& problem = kernel.problem();
    ConstructReport report;
    report.length_before = kernel.routed_length();
    const std::size_t count = problem.parts.size();
    std::vector<char> taken(count, 0);
    for (std::size_t part = 0; part < count; ++part) taken[part] = eligible(kernel, part) && (!only || (*only)[part]) ? 1 : 0;
    std::vector<std::size_t> order;
    for (std::size_t part = 0; part < count; ++part)
        if (taken[part]) order.push_back(part);
    std::vector<std::size_t> depth(count, 0);
    for (const std::size_t part : order) depth[part] = depth_of(problem, taken, part);
    std::vector<std::vector<const PadGap*>> ties(count);
    for (const auto& rule : problem.constraints.pad_gaps) {
        if (rule.sense != Sense::at_most || rule.anchor == rule.member) continue;
        ties[rule.anchor].push_back(&rule);
        ties[rule.member].push_back(&rule);
    }
    const auto effective_tier = [&](std::size_t part, const PadGap* rule) {
        return rule->hot_tier != LoopTier::standard
                   ? rule->hot_tier
                   : (problem.parts[part].field_source ? LoopTier::sw_inductor : LoopTier::standard);
    };
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (depth[a] != depth[b]) return depth[a] < depth[b];
        const PadGap* rule_a = owner_rule(problem, a);
        const PadGap* rule_b = owner_rule(problem, b);
        if (rule_a->first != rule_b->first) return rule_a->first;
        const LoopTier ta = effective_tier(a, rule_a), tb = effective_tier(b, rule_b);
        if (ta != tb) return ta > tb;
        if (rule_a->same_face != rule_b->same_face) return rule_a->same_face;
        if (ties[a].size() != ties[b].size()) return ties[a].size() > ties[b].size();
        if (rule_a->limit != rule_b->limit) return rule_a->limit < rule_b->limit;
        return a < b;
    });
    const auto all_diff_pairs = diff_pair_nets(problem);
    const auto diff_couples = diff_pair_passive_couples(problem);
    const Placement original = kernel.placement();
    for (const std::size_t part : order) {
        if (kernel.parked(part)) continue;
        if (!kernel.movable_alone(part) && !kernel.release(part))
            throw LayoutError("layout: " + problem.parts[part].reference + " could not be released from its reserved field");
        kernel.park(part);
    }
    report.taken = order.size();
    const std::vector<Point> ring = seat_ring(pitch, reach, Point{0, 0});
    std::deque<std::size_t> queue;
    std::vector<std::size_t> evictions(count, 0);
    std::vector<char> by_rule(count, 0);
    bool stuck = false;
    const std::vector<char>* scope = nullptr;
    const auto evict_budget = static_cast<std::size_t>(constants::construct_evictions.value);
    const auto evict_window = static_cast<std::size_t>(constants::construct_window.value);
    std::vector<char> leads_face(count, 0);
    std::vector<std::vector<const PadGap*>> owner_rules_map(count);
    std::vector<std::vector<const PadGap*>> extra_soft_rules_map(count);
    for (const auto& rule : problem.constraints.soft_gaps) {
        if (rule.same_face && !rule.or_under) leads_face[rule.anchor] = 1;
        if (rule.member < problem.ownership.size() && problem.ownership[rule.member].owner &&
            rule.anchor == *problem.ownership[rule.member].owner) {
            owner_rules_map[rule.member].push_back(&rule);
        } else if (!rule.path && rule.sense == Sense::at_most) {
            extra_soft_rules_map[rule.member].push_back(&rule);
        }
    }
    std::vector<std::size_t> field_source_parts;
    for (std::size_t p = 0; p < count; ++p)
        if (problem.parts[p].field_source) field_source_parts.push_back(p);
    const Box board_outline = kernel.board().outline();
    const Box board_pad_limit = grown(board_outline, -problem.rules.edge_clearance);
    const Box board_gate_limit = grown(board_outline, -problem.rules.edge_setback);
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
    const Nm emi_reach = static_cast<Nm>(constants::inductor_same_face_emi_reach.value);
    const Nm corridor_penalty = static_cast<Nm>(constants::diff_corridor_penalty.value);
    const Nm shield_penalty = static_cast<Nm>(constants::connector_shield_penalty.value);
    const Nm sw_penalty = static_cast<Nm>(constants::sw_corridor_penalty.value);
    const Nm emi_penalty = static_cast<Nm>(constants::inductor_same_face_emi_penalty.value);
    const Nm active_penalty = static_cast<Nm>(constants::opposite_active_penalty.value);
    const Nm max_root = static_cast<Nm>(constants::span_limit.value);
    const std::size_t top_k_cap = static_cast<std::size_t>(construct_top_k.value);
    const auto cand_less_for = [](Face owner_face, bool leads) {
        return [owner_face, leads](const Candidate& a, const Candidate& b) {
            const bool away_a = a.pose.face != owner_face, away_b = b.pose.face != owner_face;
            if (leads && away_a != away_b) return !away_a;
            if (a.gap != b.gap) return a.gap < b.gap;
            if (away_a != away_b) return !away_a;
            if (a.rank != b.rank) return a.rank < b.rank;
            return a.seq < b.seq;
        };
    };
    const auto seats_of = [&](std::size_t part, std::size_t limit_k, bool ignore_sibling_hull) {
        const std::vector<const PadGap*>& rules = owner_rules_map[part];
        const PadGap& rule = *rules.front();
        const Pose owner = kernel.placement()[rule.anchor];
        const Part& item = problem.parts[part];
        const bool flips = problem.footprints[item.footprint].flippable && !item.top_only;
        std::vector<const PadGap*> bound;
        const bool led = !kernel.parked(rule.anchor);
        std::vector<const PadGap*> active_rules;
        if (led) active_rules = rules;
        for (const PadGap* extra : extra_soft_rules_map[part]) {
            if (extra->anchor == rule.anchor || kernel.parked(extra->anchor)) continue;
            active_rules.push_back(extra);
        }
        std::vector<Point> centres;
        if (!active_rules.empty()) {
            if (active_rules.size() > 1) {
                std::optional<Box> pin_union;
                for (const PadGap* r : active_rules) {
                    const Pose& anchor_pose = kernel.placement()[r->anchor];
                    const Variant& anchor_var = problem.footprints[problem.parts[r->anchor].footprint].on(anchor_pose.face);
                    if (r->anchor_names.empty()) {
                        for (const Box& nb : anchor_var.name_boxes) {
                            const Box box = placed(nb, anchor_pose.at, anchor_pose.turn);
                            pin_union = pin_union ? united(*pin_union, box) : box;
                        }
                    } else {
                        for (const std::size_t name : r->anchor_names) {
                            const Box box = placed(anchor_var.name_boxes[name], anchor_pose.at, anchor_pose.turn);
                            pin_union = pin_union ? united(*pin_union, box) : box;
                        }
                    }
                }
                if (pin_union)
                    centres.push_back({(pin_union->x0 + pin_union->x1) / 2, (pin_union->y0 + pin_union->y1) / 2});
                else if (led)
                    centres.push_back(owner.at);
                else
                    centres.push_back(kernel.placement()[active_rules.front()->anchor].at);
            } else if (led) {
                centres.push_back(owner.at);
            } else {
                centres.push_back(kernel.placement()[active_rules.front()->anchor].at);
            }
        }
        for (const PadGap* tie : ties[part]) {
            const std::size_t peer = tie->anchor == part ? tie->member : tie->anchor;
            if (kernel.parked(peer)) continue;
            bound.push_back(tie);
            const Point at = kernel.placement()[peer].at;
            if (std::find(centres.begin(), centres.end(), at) == centres.end()) centres.push_back(at);
        }
        std::optional<Box> hull;
        if (led) {
            hull = gate_at(problem, rule.anchor, owner);
            if (!ignore_sibling_hull) {
                for (const std::size_t other : order)
                    if (other != part && !kernel.parked(other) && owner_rules_map[other].front()->anchor == rule.anchor)
                        hull = united(*hull, gate_at(problem, other, kernel.placement()[other]));
            }
        }
        const Nm hull_span = hull ? (hull->x1 - hull->x0) + (hull->y1 - hull->y0) : 0;
        const std::vector<SwCorridor> diff_corridors =
            led ? diff_pair_corridors(kernel, rule.anchor, owner, part, all_diff_pairs) : std::vector<SwCorridor>{};
        const std::vector<SwCorridor> sw_corridors =
            led ? sw_node_corridors(kernel, rule.anchor, owner, part) : std::vector<SwCorridor>{};
        const DiffPassiveCrossRef diff_cross_ref = diff_passive_cross_ref(kernel, part, diff_couples);
        const ConnectorShieldRef shield_ref = led ? connector_shield_ref(problem, rule.anchor, owner, part) : ConnectorShieldRef{};
        const auto active_boxes = opposite_active_boxes(kernel, part);
        std::array<std::vector<Box>, 2> source_boxes;
        for (const std::size_t src : field_source_parts) {
            if (src == part || kernel.parked(src)) continue;
            const Pose& sp = kernel.placement()[src];
            source_boxes[sp.face == Face::top ? 0 : 1].push_back(gate_at(problem, src, sp));
        }
        const bool check_under = !item.field_source && !item.field_sensitive && !field_source_parts.empty();
        const bool check_emi = item.field_sensitive && !item.field_source && !field_source_parts.empty();
        const LocalLoopRef loop_ref = build_local_loop_ref(kernel, part);
        const std::vector<Box> anchor_courts = led ? placed_court_boxes(problem, rule.anchor, owner) : std::vector<Box>{};
        std::vector<std::vector<Box>> active_anchor_boxes;
        std::vector<Face> active_anchor_faces;
        std::vector<Box> active_under_regions;
        std::vector<char> active_check_face;
        std::vector<char> active_or_under;
        active_anchor_boxes.reserve(active_rules.size());
        active_anchor_faces.reserve(active_rules.size());
        active_under_regions.reserve(active_rules.size());
        active_check_face.reserve(active_rules.size());
        active_or_under.reserve(active_rules.size());
        for (const PadGap* r : active_rules) {
            const Pose& anchor_pose = kernel.placement()[r->anchor];
            active_anchor_boxes.push_back(placed_name_boxes(problem, r->anchor, anchor_pose, r->anchor_names));
            active_anchor_faces.push_back(anchor_pose.face);
            active_under_regions.push_back(under_region_box(problem, kernel.board(), r->anchor, anchor_pose));
            const bool check_face =
                r->same_face && !(led && r->anchor != rule.anchor && rule.same_face && anchor_pose.face != owner.face);
            active_check_face.push_back(check_face ? 1 : 0);
            active_or_under.push_back(r->or_under ? 1 : 0);
        }
        std::vector<std::vector<Box>> bound_peer_boxes;
        std::vector<Nm> bound_limit_sq;
        bound_peer_boxes.reserve(bound.size());
        bound_limit_sq.reserve(bound.size());
        for (const PadGap* tie : bound) {
            const bool part_is_anchor = tie->anchor == part;
            const std::size_t peer = part_is_anchor ? tie->member : tie->anchor;
            const std::vector<std::size_t>& peer_names = part_is_anchor ? tie->member_names : tie->anchor_names;
            bound_peer_boxes.push_back(placed_name_boxes(problem, peer, kernel.placement()[peer], peer_names));
            const Nm lim = tie->limit - 1;
            bound_limit_sq.push_back(lim < 0 ? Nm{-1} : lim >= max_root ? std::numeric_limits<Nm>::max() : squared(lim));
        }
        std::array<std::array<PartLocal, turn_count>, 2> locals;
        for (int f = 0; f < 2; ++f) {
            const Face face = f == 0 ? Face::top : Face::bottom;
            const Variant& var = problem.footprints[item.footprint].on(face);
            for (int t = 0; t < turn_count; ++t) {
                const Turn turn = static_cast<Turn>(t);
                PartLocal& loc = locals[static_cast<std::size_t>(f)][static_cast<std::size_t>(t)];
                loc.gate = turned(var.gate_box, turn);
                if (var.pad_hull) {
                    loc.has_pads = true;
                    loc.pad_hull = turned(*var.pad_hull, turn);
                }
                loc.court_boxes.reserve(var.court_boxes.size());
                for (const Box& box : var.court_boxes) loc.court_boxes.push_back(turned(box, turn));
                loc.active_boxes.resize(active_rules.size());
                for (std::size_t ri = 0; ri < active_rules.size(); ++ri) {
                    const PadGap* r = active_rules[ri];
                    const std::size_t cnt = r->member_names.empty() ? var.name_boxes.size() : r->member_names.size();
                    loc.active_boxes[ri].reserve(cnt);
                    for (std::size_t bi = 0; bi < cnt; ++bi) {
                        const std::size_t idx = r->member_names.empty() ? bi : r->member_names[bi];
                        loc.active_boxes[ri].push_back(turned(var.name_boxes[idx], turn));
                    }
                }
                loc.bound_boxes.resize(bound.size());
                for (std::size_t ti = 0; ti < bound.size(); ++ti) {
                    const PadGap* tie = bound[ti];
                    const std::vector<std::size_t>& pnames = tie->anchor == part ? tie->anchor_names : tie->member_names;
                    const std::size_t cnt = pnames.empty() ? var.name_boxes.size() : pnames.size();
                    loc.bound_boxes[ti].reserve(cnt);
                    for (std::size_t bi = 0; bi < cnt; ++bi) {
                        const std::size_t idx = pnames.empty() ? bi : pnames[bi];
                        loc.bound_boxes[ti].push_back(turned(var.name_boxes[idx], turn));
                    }
                }
                if (loop_ref.active) {
                    const auto centroid = [&](const std::vector<std::size_t>& pads) -> std::optional<Point> {
                        __int128 sx = 0, sy = 0;
                        std::size_t cnt = 0;
                        for (const std::size_t pad : pads) {
                            if (pad >= var.pads.size()) continue;
                            const Point c = turned(var.pads[pad].centre, turn);
                            sx += c.x;
                            sy += c.y;
                            ++cnt;
                        }
                        if (cnt == 0) return std::nullopt;
                        return Point{static_cast<Nm>(sx / static_cast<__int128>(cnt)),
                                     static_cast<Nm>(sy / static_cast<__int128>(cnt))};
                    };
                    const auto p0 = centroid(loop_ref.pads0);
                    const auto p1 = centroid(loop_ref.pads1);
                    if (p0 && p1) {
                        loc.has_loop = true;
                        loc.loop_p0 = *p0;
                        loc.loop_p1 = *p1;
                    }
                }
            }
        }
        const auto rules_faced_fast = [&](const Box& gate, Face face) {
            for (std::size_t ri = 0; ri < active_rules.size(); ++ri) {
                if (!active_check_face[ri] || face == active_anchor_faces[ri]) continue;
                if (!active_or_under[ri] || !box_in_under_region(gate, active_under_regions[ri], under_margin))
                    return false;
            }
            return true;
        };
        const auto corridor_cost_fast = [&](const Box& gate, const Pose& pose, const PartLocal& loc) -> Nm {
            const Face face = pose.face;
            const Point at = pose.at;
            Nm penalty = 0;
            if (check_under) {
                const auto& opp = source_boxes[face == Face::top ? 1 : 0];
                std::size_t hits = 0;
                for (const Box& sb : opp)
                    if (overlaps(gate, sb)) ++hits;
                penalty += static_cast<Nm>(hits) * sw_penalty;
            }
            if (check_emi) {
                const auto& same = source_boxes[face == Face::top ? 0 : 1];
                std::size_t hits = 0;
                for (const Box& sb : same)
                    if (!gap_at_least(gate, sb, emi_reach)) ++hits;
                penalty += static_cast<Nm>(hits) * emi_penalty;
            }
            if (loc.has_loop) penalty += static_cast<Nm>(local_loop_crosses_fast(loop_ref, loc, at)) * sw_penalty;
            penalty += static_cast<Nm>(count_opposite_active(active_boxes, gate, face)) * active_penalty;
            if (diff_cross_ref.active())
                penalty += static_cast<Nm>(diff_passive_crosses(problem, diff_cross_ref, part, pose)) * corridor_penalty;
            if (shield_ref.active())
                penalty += static_cast<Nm>(connector_shield_hits(problem, shield_ref, part, pose)) * shield_penalty;
            if (face != owner.face) return penalty;
            if (!diff_corridors.empty()) penalty += static_cast<Nm>(count_corridors_box(gate, diff_corridors)) * corridor_penalty;
            if (!sw_corridors.empty()) penalty += static_cast<Nm>(count_corridors_box(gate, sw_corridors)) * sw_penalty;
            return penalty;
        };
        std::vector<Face> allowed_faces;
        for (const Face face : {owner.face, opposite(owner.face)}) {
            if (face != original[part].face && !flips) continue;
            bool strict_blocked = false;
            for (std::size_t ri = 0; ri < active_rules.size(); ++ri)
                if (active_check_face[ri] && !active_or_under[ri] && face != active_anchor_faces[ri]) {
                    strict_blocked = true;
                    break;
                }
            if (!strict_blocked) allowed_faces.push_back(face);
        }
        std::vector<Candidate> candidates;
        candidates.reserve(ring.size());
        std::vector<Nm> bound_sq_buf(bound.size(), 0);
        const Pose orig_pose = original[part];
        bool saw_original = false;
        std::size_t seq = 0;
        for (const Point centre : centres)
            for (std::size_t rank = 0; rank < ring.size(); ++rank) {
                const Point at = shifted(centre, ring[rank]);
                for (int turn = 0; turn < turn_count; ++turn)
                    for (const Face face : allowed_faces) {
                        const PartLocal& loc = locals[face == Face::top ? 0 : 1][static_cast<std::size_t>(turn)];
                        const Box gate = shifted(loc.gate, at);
                        if (loc.has_pads && !inside(shifted(loc.pad_hull, at), board_pad_limit)) continue;
                        if (!item.edge && problem.rules.edge_setback > 0 && !inside(gate, board_gate_limit)) continue;
                        if (!item.edge && !loc.has_pads && !inside(gate, board_outline)) continue;
                        if (led && face == owner.face && overlaps_court_boxes(anchor_courts, loc.court_boxes, at))
                            continue;
                        if (!active_rules.empty() && !rules_faced_fast(gate, face)) continue;
                        bool within = true;
                        for (std::size_t ti = 0; ti < bound.size(); ++ti) {
                            const Nm sq = fast_squared_gap(bound_peer_boxes[ti], loc.bound_boxes[ti], at);
                            if (bound_limit_sq[ti] < 0 || sq > bound_limit_sq[ti]) {
                                within = false;
                                break;
                            }
                            bound_sq_buf[ti] = sq;
                        }
                        if (!within) continue;
                        Nm gap = 0;
                        for (std::size_t ri = 0; ri < active_rules.size(); ++ri)
                            gap += squared_to_length(fast_squared_gap(active_anchor_boxes[ri], loc.active_boxes[ri], at));
                        for (std::size_t ti = 0; ti < bound.size(); ++ti) gap += squared_to_length(bound_sq_buf[ti]);
                        Nm spread_cost = 0;
                        if (hull) {
                            const Box grown_hull = united(*hull, gate);
                            spread_cost = (grown_hull.x1 - grown_hull.x0) + (grown_hull.y1 - grown_hull.y0) - hull_span;
                        }
                        const Pose pose{at, static_cast<Turn>(turn), face};
                        if (pose == orig_pose) saw_original = true;
                        candidates.push_back(
                            {pose, gap + spread_cost + corridor_cost_fast(gate, pose, loc), rank, seq++});
                    }
            }
        if (!active_rules.empty() && !saw_original) {
            const PartLocal& orig_loc =
                locals[orig_pose.face == Face::top ? 0 : 1][static_cast<std::size_t>(orig_pose.turn)];
            const Box orig_gate = shifted(orig_loc.gate, orig_pose.at);
            if (rules_faced_fast(orig_gate, orig_pose.face)) {
                Nm orig_gap = 0;
                for (std::size_t ri = 0; ri < active_rules.size(); ++ri)
                    orig_gap +=
                        squared_to_length(fast_squared_gap(active_anchor_boxes[ri], orig_loc.active_boxes[ri], orig_pose.at));
                candidates.push_back(
                    {orig_pose, orig_gap + corridor_cost_fast(orig_gate, orig_pose, orig_loc),
                     ring.size(), seq++});
            }
        }
        const auto cmp = cand_less_for(owner.face, leads_face[part] != 0);
        if (limit_k > 0 && candidates.size() > limit_k) {
            std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(limit_k),
                             candidates.end(), cmp);
            candidates.resize(limit_k);
            std::sort(candidates.begin(), candidates.end(), cmp);
        } else if (candidates.size() > top_k_cap) {
            std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(top_k_cap),
                             candidates.end(), cmp);
            std::sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(top_k_cap), cmp);
        } else {
            std::sort(candidates.begin(), candidates.end(), cmp);
        }
        return candidates;
    };
    const auto orient_ic_for_inductor = [&](std::size_t part, const PadGap& rule) {
        if (effective_tier(part, &rule) != LoopTier::sw_inductor) return;
        const std::size_t ic = rule.anchor;
        const Part& ic_item = problem.parts[ic];
        if (kernel.parked(ic) || ic_item.fixed || ic_item.connector || ic_item.module ||
            ic_item.corner || ic_item.edge)
            return;
        for (const std::size_t child : order)
            if (!kernel.parked(child) && owner_rules_map[child].front()->anchor == ic) return;
        const Nm limit_sq = squared(rule.reach);
        const auto best_legal_seat = [&]() -> std::pair<bool, Nm> {
            const std::vector<Candidate> cands = seats_of(part, 0, false);
            Nm best_sq = std::numeric_limits<Nm>::max();
            bool within = false;
            const Pose& anchor_pose = kernel.placement()[ic];
            for (const Candidate& cand : cands) {
                if (cand.pose.face == Face::bottom &&
                    crowds_escape(problem, kernel.placement(), part, cand.pose))
                    continue;
                if (kernel.seat_rejection(part, cand.pose)) continue;
                const Nm sq = squared_pad_gap(problem, rule, anchor_pose, cand.pose);
                if (sq <= limit_sq) within = true;
                if (sq < best_sq) best_sq = sq;
                if (within && sq == 0) break;
            }
            return {within, best_sq};
        };
        const auto [orig_within, orig_best_sq] = best_legal_seat();
        if (orig_within) return;
        const Snapshot orig_snap = kernel.snapshot();
        const Pose orig_ic = kernel.placement()[ic];
        std::optional<Turn> best_turn;
        bool best_within = false;
        Nm best_sq = orig_best_sq;
        for (int offset = 1; offset < turn_count; ++offset) {
            kernel.restore(orig_snap);
            const Turn candidate_turn =
                static_cast<Turn>((static_cast<int>(orig_ic.turn) + offset) % turn_count);
            const Pose rotated{orig_ic.at, candidate_turn, orig_ic.face};
            if (!kernel.move(ic, rotated)) continue;
            const auto [cand_within, cand_sq] = best_legal_seat();
            if (cand_within) {
                if (!best_within || cand_sq < best_sq) {
                    best_within = true;
                    best_sq = cand_sq;
                    best_turn = candidate_turn;
                }
            } else if (!best_within && cand_sq < best_sq) {
                best_sq = cand_sq;
                best_turn = candidate_turn;
            }
        }
        kernel.restore(orig_snap);
        if (best_turn) kernel.move(ic, Pose{orig_ic.at, *best_turn, orig_ic.face});
    };
    const auto drain = [&](bool firm, bool deep) {
    while (!queue.empty()) {
        const std::size_t part = queue.front();
        queue.pop_front();
        const PadGap& rule = *owner_rules_map[part].front();
        const Part& item = problem.parts[part];
        if (firm) orient_ic_for_inductor(part, rule);
        std::vector<Candidate> candidates = seats_of(part, 0, false);
        const std::size_t initial_sorted = std::min(candidates.size(), top_k_cap);
        bool all_sorted = initial_sorted == candidates.size();
        const auto ensure_all_sorted = [&] {
            if (all_sorted) return;
            const auto cmp = cand_less_for(kernel.placement()[rule.anchor].face, leads_face[part] != 0);
            std::sort(candidates.begin() + static_cast<std::ptrdiff_t>(initial_sorted), candidates.end(), cmp);
            all_sorted = true;
        };
        bool seated = false;
        for (std::size_t index = 0; index < initial_sorted; ++index) {
            const Candidate& candidate = candidates[index];
            if (candidate.pose.face == Face::bottom && crowds_escape(problem, kernel.placement(), part, candidate.pose)) continue;
            if (!kernel.seat(part, candidate.pose)) continue;
            seated = true;
            break;
        }
        if (!seated && !all_sorted) {
            ensure_all_sorted();
            for (std::size_t index = initial_sorted; index < candidates.size(); ++index) {
                const Candidate& candidate = candidates[index];
                if (candidate.pose.face == Face::bottom && crowds_escape(problem, kernel.placement(), part, candidate.pose)) continue;
                if (!kernel.seat(part, candidate.pose)) continue;
                seated = true;
                break;
            }
        }
        std::size_t tried = 0;
        for (std::size_t index = 0; !seated && index < candidates.size() && tried < evict_window; ++index) {
            if (index >= initial_sorted) ensure_all_sorted();
            const Pose& pose = candidates[index].pose;
            std::vector<std::pair<std::size_t, Pose>> lifted;
            std::optional<Snapshot> before;
            bool open = false;
            while (true) {
                const auto refusal = kernel.seat_rejection(part, pose);
                if (!refusal) {
                    open = true;
                    break;
                }
                const std::size_t blocker = refusal->other;
                if (blocker == part || !taken[blocker] || kernel.parked(blocker) || !by_rule[blocker]) break;
                if (scope && !(*scope)[blocker]) break;
                if (evictions[part] + lifted.size() >= evict_budget) break;
                if (!before) before = kernel.snapshot();
                lifted.emplace_back(blocker, kernel.placement()[blocker]);
                kernel.park(blocker);
            }
            if (!lifted.empty()) ++tried;
            if (open && !lifted.empty() && kernel.seat(part, pose)) {
                evictions[part] += lifted.size();
                for (const auto& [blocker, held] : lifted) {
                    by_rule[blocker] = 0;
                    queue.push_back(blocker);
                }
                seated = true;
                break;
            }
            if (!lifted.empty()) {
                std::vector<Move> back;
                back.reserve(lifted.size());
                for (auto entry = lifted.rbegin(); entry != lifted.rend(); ++entry)
                    back.push_back({entry->first, entry->second});
                if (!kernel.seat_together(back)) kernel.restore(*before);
            }
        }
        if (seated) {
            by_rule[part] = 1;
            continue;
        }
        if (!seated && deep) {
            const auto tied = [&](std::size_t other) {
                return std::any_of(ties[part].begin(), ties[part].end(),
                                   [&](const PadGap* tie) { return tie->anchor == other || tie->member == other; });
            };
            const auto area = [&](std::size_t member) {
                const Box gate = problem.footprints[problem.parts[member].footprint].top.gate_box;
                return static_cast<double>(gate.x1 - gate.x0) * static_cast<double>(gate.y1 - gate.y0);
            };
            const auto node_budget = static_cast<std::size_t>(constants::construct_nodes.value);
            const auto branches = static_cast<std::size_t>(constants::construct_branches.value);
            const auto spacing = static_cast<Nm>(constants::construct_spacing.value);
            bool arranged = false;
            for (const bool wide : {false, true}) {
                std::vector<std::size_t> cluster{part};
                for (const std::size_t other : order)
                    if (other != part && by_rule[other] && !kernel.parked(other) &&
                        (owner_rules_map[other].front()->anchor == rule.anchor || (wide && tied(other))))
                        cluster.push_back(other);
                const Snapshot before = kernel.snapshot();
                std::map<std::size_t, Pose> held_at;
                std::vector<char> in_cluster(count, 0);
                for (const std::size_t member : cluster) {
                    in_cluster[member] = 1;
                    held_at.emplace(member, kernel.placement()[member]);
                    if (member != part) kernel.park(member);
                }
                std::vector<std::size_t> cluster_sources;
                std::vector<std::size_t> cluster_hosts;
                for (const std::size_t member : cluster) {
                    if (problem.parts[member].field_source) cluster_sources.push_back(member);
                    if (opposite_active_host(problem.parts[member])) cluster_hosts.push_back(member);
                }
                const auto pose_key_of = [&](std::size_t p) -> PoseKey {
                    if (kernel.parked(p)) return {true, 0, 0, 0, 0};
                    const Pose& pose = kernel.placement()[p];
                    return {false, pose.at.x, pose.at.y, static_cast<int>(pose.turn), static_cast<int>(pose.face)};
                };
                std::map<std::pair<std::size_t, std::vector<PoseKey>>, std::vector<Candidate>> seat_cache;
                const auto cached_seats = [&](std::size_t member) -> const std::vector<Candidate>& {
                    std::vector<PoseKey> key;
                    const std::size_t member_anchor = owner_rules_map[member].front()->anchor;
                    key.push_back(pose_key_of(member_anchor));
                    for (const PadGap* extra : extra_soft_rules_map[member])
                        if (extra->anchor != member_anchor && in_cluster[extra->anchor])
                            key.push_back(pose_key_of(extra->anchor));
                    for (const PadGap* tie : ties[member]) {
                        const std::size_t peer = tie->anchor == member ? tie->member : tie->anchor;
                        if (in_cluster[peer]) key.push_back(pose_key_of(peer));
                    }
                    for (const std::size_t src : cluster_sources)
                        if (src != member) key.push_back(pose_key_of(src));
                    if (opposite_active_guest(problem.parts[member]))
                        for (const std::size_t host : cluster_hosts)
                            if (host != member) key.push_back(pose_key_of(host));
                    for (const DiffPassiveCouple& couple : diff_couples) {
                        if (couple.first == member && in_cluster[couple.second])
                            key.push_back(pose_key_of(couple.second));
                        else if (couple.second == member && in_cluster[couple.first])
                            key.push_back(pose_key_of(couple.first));
                    }
                    const auto cache_key = std::make_pair(member, std::move(key));
                    auto it = seat_cache.find(cache_key);
                    if (it == seat_cache.end())
                        it = seat_cache.emplace(cache_key, seats_of(member, top_k_cap, true)).first;
                    return it->second;
                };
                std::size_t nodes = 0;
                const std::function<bool(std::size_t)> place_all = [&](std::size_t index) {
                    if (index == cluster.size()) return true;
                    if (nodes++ >= node_budget) return false;
                    const std::size_t member = cluster[index];
                    std::vector<Pose> used;
                    for (const Candidate& seat : cached_seats(member)) {
                        if (used.size() >= branches) break;
                        if (std::any_of(used.begin(), used.end(), [&](const Pose& tried) {
                                return tried.face == seat.pose.face &&
                                       squared(tried.at.x - seat.pose.at.x) + squared(tried.at.y - seat.pose.at.y) < squared(spacing);
                            }))
                            continue;
                        if (seat.pose.face == Face::bottom && crowds_escape(problem, kernel.placement(), member, seat.pose)) continue;
                        if (!kernel.seat(member, seat.pose)) continue;
                        used.push_back(seat.pose);
                        if (place_all(index + 1)) return true;
                        kernel.park(member);
                    }
                    return false;
                };
                const std::vector<std::size_t> listed = cluster;
                for (const bool largest_first : {false, true}) {
                    cluster = listed;
                    std::stable_sort(cluster.begin(), cluster.end(), [&](std::size_t a, std::size_t b) {
                        if (largest_first && area(a) != area(b)) return area(a) > area(b);
                        return owner_rules_map[a].front()->limit < owner_rules_map[b].front()->limit;
                    });
                    nodes = 0;
                    if (place_all(0)) {
                        arranged = true;
                        break;
                    }
                }
                if (arranged) break;
                std::vector<Move> back;
                for (const std::size_t member : listed)
                    if (member != part) back.push_back({member, held_at.at(member)});
                if (!back.empty() && !kernel.seat_together(back)) kernel.restore(before);
            }
            if (arranged) {
                ++report.searched;
                by_rule[part] = 1;
                continue;
            }
        }
        if (!firm) {
            stuck = true;
            queue.clear();
            return;
        }
        if (kernel.seat(part, original[part])) {
            ++report.returned;
            continue;
        }
        report.unseated.push_back(item.reference);
        std::map<std::string, std::size_t> tally;
        for (const Candidate& candidate : candidates)
            if (const auto refusal = kernel.seat_rejection(part, candidate.pose))
                ++tally[std::string(breach_name(refusal->kind)) + " against " + problem.parts[refusal->other].reference +
                        (refusal->other == part ? "" : !taken[refusal->other] ? " (kept from the first stage)" : by_rule[refusal->other] ? " (seated by rule)" : " (returned to its first seat)")];
        std::vector<std::pair<std::size_t, std::string>> ranked;
        for (const auto& [cause, seen] : tally) ranked.emplace_back(seen, cause);
        std::sort(ranked.rbegin(), ranked.rend());
        std::string line = item.reference + " (owner " + problem.parts[rule.anchor].reference + ", " +
                           std::to_string(candidates.size()) + " seats within its tie):";
        for (std::size_t index = 0; index < ranked.size() && index < cause_rows; ++index)
            line += " " + std::to_string(ranked[index].first) + " x " + ranked[index].second + ";";
        if (const auto refusal = kernel.seat_rejection(part, original[part]))
            line += " first seat refused by " + std::string(breach_name(refusal->kind)) + " against " + problem.parts[refusal->other].reference;
        report.causes.push_back(std::move(line));
    }
    };
    if (arrange) {
        std::vector<std::size_t> root_of(count, count);
        for (const std::size_t part : order) {
            std::size_t at = part;
            while (taken[at]) at = *problem.ownership[at].owner;
            root_of[part] = at;
        }
        std::vector<std::size_t> roots;
        for (std::size_t part = 0; part < count; ++part)
            if (!taken[part] && movable_root(kernel, part) && (!only || (*only)[part])) roots.push_back(part);
        std::vector<std::vector<std::size_t>> members(count);
        std::vector<double> weight(count, 0);
        const auto area = [&](std::size_t member) {
            const Box gate = problem.footprints[problem.parts[member].footprint].top.gate_box;
            return static_cast<double>(gate.x1 - gate.x0) * static_cast<double>(gate.y1 - gate.y0);
        };
        for (const std::size_t root : roots) weight[root] = area(root);
        for (const std::size_t part : order) {
            members[root_of[part]].push_back(part);
            weight[root_of[part]] += area(part);
        }
        for (const std::size_t part : order)
            if (!movable_root(kernel, root_of[part]) || (only && !(*only)[root_of[part]])) queue.push_back(part);
        drain(true, true);
        std::stable_sort(roots.begin(), roots.end(), [&](std::size_t a, std::size_t b) { return weight[a] > weight[b]; });
        std::vector<char> bound(count, 0);
        for (const std::size_t root : roots) {
            bound[root] = kernel.releasable(root) ? 0 : 1;
            if (bound[root]) continue;
            if (!kernel.movable_alone(root) && !kernel.release(root))
                throw LayoutError("layout: " + problem.parts[root].reference + " could not be released from its reserved field");
            kernel.park(root);
        }
        report.roots = roots.size();
        const Nm span = problem.board.width + problem.board.height;
        const std::vector<Point> sweep = seat_ring(static_cast<Nm>(constants::construct_sweep.value), span, Point{0, 0});
        const Box outline = kernel.board().outline();
        for (const std::size_t root : roots) {
            std::vector<char> inside(count, 0);
            inside[root] = 1;
            for (const std::size_t member : members[root]) inside[member] = 1;
            double sum_x = 0, sum_y = 0, pulls = 0;
            for (const Net& net : problem.nets) {
                if (net.category == Category::plane) continue;
                if (std::none_of(net.pins.begin(), net.pins.end(), [&](const Pin& pin) { return inside[pin.part] != 0; })) continue;
                for (const Pin& pin : net.pins) {
                    if (inside[pin.part] || kernel.parked(pin.part)) continue;
                    sum_x += static_cast<double>(kernel.placement()[pin.part].at.x);
                    sum_y += static_cast<double>(kernel.placement()[pin.part].at.y);
                    pulls += 1;
                }
            }
            for (std::size_t mate = 0; mate < count; ++mate) {
                if (inside[mate] || kernel.parked(mate) || problem.parts[mate].group != problem.parts[root].group) continue;
                sum_x += static_cast<double>(kernel.placement()[mate].at.x);
                sum_y += static_cast<double>(kernel.placement()[mate].at.y);
                pulls += 1;
            }
            const Point target = pulls > 0 ? Point{static_cast<Nm>(sum_x / pulls), static_cast<Nm>(sum_y / pulls)}
                                           : Point{(outline.x0 + outline.x1) / 2, (outline.y0 + outline.y1) / 2};
            const Point snapped{target.x - target.x % pitch, target.y - target.y % pitch};
            const Part& item = problem.parts[root];
            const bool flips = problem.footprints[item.footprint].flippable && !item.top_only;
            bool built = false;
            scope = &inside;
            std::optional<Box> held;
            for (std::size_t mate = 0; mate < count; ++mate) {
                if (inside[mate] || kernel.parked(mate) || problem.parts[mate].group != item.group) continue;
                const Box box = gate_at(problem, mate, kernel.placement()[mate]);
                held = held ? united(*held, box) : box;
            }
            const auto attempt = [&](std::size_t budget, const std::optional<Box>& within) {
                std::size_t tried = 0;
                for (std::size_t rank = 0; tried < budget && rank < sweep.size(); ++rank) {
                    const Point at = shifted(snapped, sweep[rank]);
                    if (at.x < outline.x0 || at.x > outline.x1 || at.y < outline.y0 || at.y > outline.y1) continue;
                    bool legal = false;
                    for (const Face face : {original[root].face, original[root].face == Face::top ? Face::bottom : Face::top}) {
                        if (face != original[root].face && !flips) continue;
                        for (int turn = 0; turn < turn_count; ++turn) {
                            const Pose pose{at, static_cast<Turn>(turn), face};
                            if (within && !layout::inside(gate_at(problem, root, pose), *within)) continue;
                            if (face == Face::bottom && crowds_escape(problem, kernel.placement(), root, pose)) continue;
                            const Snapshot standing = kernel.snapshot();
                            if (!(bound[root] ? kernel.move(root, pose) : kernel.seat(root, pose))) continue;
                            legal = true;
                            ++report.trials;
                            stuck = false;
                            queue.assign(members[root].begin(), members[root].end());
                            drain(false, false);
                            if (!stuck && !kernel.breach(root)) return true;
                            for (const std::size_t member : members[root]) {
                                if (!kernel.parked(member)) kernel.park(member);
                                by_rule[member] = 0;
                            }
                            if (bound[root]) kernel.restore(standing);
                            else kernel.park(root);
                        }
                    }
                    if (legal) ++tried;
                }
                return false;
            };
            const Snapshot unfreed = kernel.snapshot();
            const bool free = !bound[root] || kernel.free_field(root);
            built = free && ((held && attempt(static_cast<std::size_t>(constants::construct_trials.value), held)) ||
                             attempt(static_cast<std::size_t>(constants::construct_trials.value), std::nullopt));
            scope = nullptr;
            if (built) {
                ++report.arranged;
                continue;
            }
            if (bound[root]) kernel.restore(unfreed);
            report.kept.push_back(item.reference + " (" + std::to_string(members[root].size()) + " owned parts)");
            bool back = bound[root] || kernel.seat(root, original[root]);
            for (std::size_t rank = 0; !back && rank < sweep.size(); ++rank)
                for (int turn = 0; !back && turn < turn_count; ++turn)
                    back = kernel.seat(root, Pose{shifted(original[root].at, sweep[rank]), static_cast<Turn>(turn), original[root].face});
            if (!back) {
                report.unseated.push_back(item.reference);
                const auto refused = kernel.seat_rejection(root, original[root]);
                report.causes.push_back(item.reference + " (unowned): its first seat is refused by " +
                                        (refused ? std::string(breach_name(refused->kind)) + " against " +
                                                       (refused->other < count ? problem.parts[refused->other].reference : std::string("the board"))
                                                 : std::string("nothing")) +
                                        "; no seat on the board at the sweep pitch");
                if (refused && refused->kind == Breach::dispersion) {
                    std::optional<Box> hull;
                    double total = 0;
                    std::array<std::size_t, edge_count> extreme{root, root, root, root};
                    for (std::size_t mate = 0; mate < count; ++mate) {
                        if (mate == root || kernel.parked(mate) || problem.parts[mate].group != item.group) continue;
                        const Box box = gate_at(problem, mate, kernel.placement()[mate]);
                        total += static_cast<double>(box.width()) * static_cast<double>(box.height());
                        if (!hull || box.y0 < hull->y0) extreme[0] = mate;
                        if (!hull || box.y1 > hull->y1) extreme[1] = mate;
                        if (!hull || box.x0 < hull->x0) extreme[2] = mate;
                        if (!hull || box.x1 > hull->x1) extreme[3] = mate;
                        hull = hull ? united(*hull, box) : box;
                    }
                    if (hull) {
                        std::ostringstream line;
                        line << item.reference << ": subsystem " << item.group << " already spans " << to_mm(hull->width()) << " x "
                             << to_mm(hull->height()) << " mm for " << total / (constants::nano_scale.value * constants::nano_scale.value)
                             << " mm2 of parts, limit " << problem.rules.dispersion_limit << " times that; outermost parts north "
                             << problem.parts[extreme[0]].reference << ", south " << problem.parts[extreme[1]].reference << ", west "
                             << problem.parts[extreme[2]].reference << ", east " << problem.parts[extreme[3]].reference;
                        report.causes.push_back(line.str());
                    }
                }
                continue;
            }
            queue.assign(members[root].begin(), members[root].end());
            drain(true, true);
        }
    } else {
        queue.assign(order.begin(), order.end());
        drain(true, true);
    }
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::construct_rounds.value); ++round) {
        for (const std::size_t part : order) {
            if (!by_rule[part] || kernel.parked(part)) continue;
            const PadGap& rule = *owner_rule(problem, part);
            if (!rule.same_face || pair_faced_under(problem, kernel.board(), rule.anchor, kernel.placement()[rule.anchor], part,
                                                    kernel.placement()[part], rule.or_under))
                continue;
            kernel.park(part);
            by_rule[part] = 0;
            queue.push_back(part);
        }
        if (queue.empty()) break;
        drain(true, true);
    }
    report.seated = static_cast<std::size_t>(std::count(by_rule.begin(), by_rule.end(), 1));
    report.length_after = kernel.routed_length();
    return report;
}

std::size_t owner_root(const Problem& problem, std::size_t part) {
    std::size_t at = part;
    for (std::size_t depth = 0; !problem.ownership.empty() && problem.ownership[at].owner && depth < problem.parts.size(); ++depth)
        at = *problem.ownership[at].owner;
    return at;
}

ConstructReport construct_afresh(Kernel& kernel, Nm pitch, Nm reach, std::size_t part) {
    const Problem& problem = kernel.problem();
    const std::size_t root = owner_root(problem, part);
    std::vector<char> scope = owned_under(problem, root);
    scope[root] = 1;
    return construct_owned(kernel, pitch, reach, true, &scope);
}

std::string construct_summary(const ConstructReport& report) {
    std::string out = "constructor: took " + std::to_string(report.taken) + " owned parts off the board, seated " +
                      std::to_string(report.seated) + " by rule, returned " + std::to_string(report.returned) +
                      " to their first seats, could not seat " + std::to_string(report.unseated.size()) + "; " +
                      std::to_string(report.searched) + " needed their owner's parts arranged together\n";
    if (report.roots != 0)
        out += "  took " + std::to_string(report.roots) + " unowned parts off the board with their owned parts, placed " +
               std::to_string(report.arranged) + " of them afresh after " + std::to_string(report.trials) + " trial seats\n";
    out += "  wire length " + std::to_string(report.length_before) + " nm before, " + std::to_string(report.length_after) + " nm after\n";
    for (const auto& name : report.kept) out += "  no fresh place, kept beside its first seat: " + name + "\n";
    for (const auto& name : report.unseated) out += "  unseated: " + name + "\n";
    for (const auto& cause : report.causes) out += "  " + cause + "\n";
    return out;
}

}
