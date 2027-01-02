#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace detail {
bool variant_is_true_2d_bga(const Variant& variant);
}
namespace {

constexpr NamedConstant perimeter_ic_max_pads{
    "perimeter_ic_max_pads", 48, "pads", "policy",
    "maximum SMD pad count for integrated circuits scored for differential-pair and oscillator perimeter facing and opposite-face array shadow clearance"};
constexpr NamedConstant bga_shadow_margin_nm{
    "bga_shadow_margin_nm", 1000000, "nm", "physical",
    "minimum perimeter escape depth from differential-pair or oscillator pads clear of an opposite-face fine-pitch array footprint"};
constexpr NamedConstant perimeter_edge_min_offset_nm{
    "perimeter_edge_min_offset_nm", 100000, "nm", "policy",
    "minimum pad offset from component body center along the dominant axis required to treat a pad as residing on a perimeter edge"};
[[maybe_unused]] constexpr std::array layout_stage_turn_local_registry{
    perimeter_ic_max_pads, bga_shadow_margin_nm, perimeter_edge_min_offset_nm};

int orient_sign(Point origin, Point a, Point b) {
    const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                           static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
    return cross > 0 ? 1 : cross < 0 ? -1 : 0;
}

bool on_segment(Point a, Point b, Point p) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

bool segments_hit(Point a, Point b, Point c, Point d) {
    if (a == c || a == d || b == c || b == d) return false;
    const int o1 = orient_sign(a, b, c), o2 = orient_sign(a, b, d);
    const int o3 = orient_sign(c, d, a), o4 = orient_sign(c, d, b);
    if (o1 != o2 && o3 != o4) return true;
    return (o1 == 0 && on_segment(a, b, c)) || (o2 == 0 && on_segment(a, b, d)) ||
           (o3 == 0 && on_segment(c, d, a)) || (o4 == 0 && on_segment(c, d, b));
}

std::vector<Point> pad_centres(const Kernel& kernel, std::size_t part, std::size_t net) {
    std::vector<Point> centres;
    if (kernel.parked(part)) return centres;
    const Problem& problem = kernel.problem();
    const Pose& at = kernel.placement()[part];
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(at.face);
    const auto& pad_nets = problem.parts[part].pad_nets;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        if (pad_nets[pad] != static_cast<int>(net)) continue;
        centres.push_back(placed(variant.pads[pad].centre, at.at, at.turn));
    }
    return centres;
}

std::optional<Point> centroid_of_matching_pads(const Problem& problem, std::size_t part, const Pose& at, int net) {
    const Part& subject = problem.parts[part];
    const Variant& variant = problem.footprints[subject.footprint].on(at.face);
    __int128 sx = 0, sy = 0;
    std::size_t count = 0;
    const std::size_t limit = std::min(variant.pads.size(), subject.pad_nets.size());
    for (std::size_t pad = 0; pad < limit; ++pad) {
        if (subject.pad_nets[pad] != net) continue;
        const Point centre = placed(variant.pads[pad].centre, at.at, at.turn);
        sx += centre.x;
        sy += centre.y;
        ++count;
    }
    if (count == 0) return std::nullopt;
    return Point{static_cast<Nm>(sx / static_cast<__int128>(count)),
                 static_cast<Nm>(sy / static_cast<__int128>(count))};
}

std::optional<Point> pad_centroid(const Kernel& kernel, std::size_t part, std::size_t net) {
    if (kernel.parked(part)) return std::nullopt;
    return centroid_of_matching_pads(kernel.problem(), part, kernel.placement()[part], static_cast<int>(net));
}

struct DiffScore {
    std::size_t all_reversed = 0;
    std::size_t hard_cross = 0;
    std::size_t flow_reversals = 0;
    double diff_span = 0.0;
};

struct TurnRules {
    std::vector<std::optional<std::size_t>> owner_of;
    std::vector<std::vector<const PadGap*>> member_rules;
    std::vector<std::vector<const PadGap*>> anchor_rules;
};

TurnRules build_turn_rules(const Problem& problem) {
    TurnRules rules;
    rules.owner_of.resize(problem.parts.size());
    rules.member_rules.resize(problem.parts.size());
    rules.anchor_rules.resize(problem.parts.size());
    for (std::size_t part = 0; part < problem.ownership.size() && part < rules.owner_of.size(); ++part)
        if (problem.ownership[part].owner) rules.owner_of[part] = problem.ownership[part].owner;
    const auto add_rules = [&](const std::vector<PadGap>& list, bool skip_derived) {
        for (const PadGap& rule : list) {
            if (rule.sense != Sense::at_most || (skip_derived && rule.derived)) continue;
            if (!rules.owner_of[rule.member]) rules.owner_of[rule.member] = rule.anchor;
            rules.member_rules[rule.member].push_back(&rule);
            rules.anchor_rules[rule.anchor].push_back(&rule);
        }
    };
    add_rules(problem.constraints.soft_gaps, false);
    add_rules(problem.constraints.pad_gaps, true);
    return rules;
}

bool best_remote_diff_link(const Kernel& kernel, std::size_t remote, Point c_part_p, Point c_part_n,
                           std::size_t net_p, std::size_t net_n, std::size_t& best_crossed,
                           double& best_span, Point& best_rp, Point& best_rn) {
    const std::vector<Point> rem_p = pad_centres(kernel, remote, net_p);
    const std::vector<Point> rem_n = pad_centres(kernel, remote, net_n);
    if (rem_p.empty() || rem_n.empty()) return false;
    bool found = false;
    best_span = std::numeric_limits<double>::infinity();
    for (const Point rp : rem_p) {
        for (const Point rn : rem_n) {
            const std::size_t crossed = segments_hit(c_part_p, rp, c_part_n, rn) ? 1 : 0;
            const double span =
                std::hypot(static_cast<double>(c_part_p.x - rp.x), static_cast<double>(c_part_p.y - rp.y)) +
                std::hypot(static_cast<double>(c_part_n.x - rn.x), static_cast<double>(c_part_n.y - rn.y));
            if (!found || std::tie(crossed, span) < std::tie(best_crossed, best_span)) {
                found = true;
                best_crossed = crossed;
                best_span = span;
                best_rp = rp;
                best_rn = rn;
            }
        }
    }
    return found;
}

DiffScore diff_crossings(const Kernel& kernel, std::size_t part,
                         const std::vector<std::pair<std::size_t, std::size_t>>& pairs) {
    const Problem& problem = kernel.problem();
    std::size_t hard_cross = 0, flow_reversals = 0, links_evaluated = 0;
    double diff_span = 0.0;
    const Box body = body_at(problem, part, kernel.placement()[part]);
    const __int128 body_x2 = static_cast<__int128>(body.x0) + static_cast<__int128>(body.x1);
    const __int128 body_y2 = static_cast<__int128>(body.y0) + static_cast<__int128>(body.y1);
    for (const auto& [net_p, net_n] : pairs) {
        const auto c_part_p = pad_centroid(kernel, part, net_p);
        const auto c_part_n = pad_centroid(kernel, part, net_n);
        if (!c_part_p || !c_part_n) continue;
        std::vector<std::size_t> remotes;
        for (const Pin& pin : problem.nets[net_p].pins) {
            if (pin.part == part || kernel.parked(pin.part)) continue;
            if (std::find(remotes.begin(), remotes.end(), pin.part) != remotes.end()) continue;
            const auto& rnets = problem.parts[pin.part].pad_nets;
            if (std::find(rnets.begin(), rnets.end(), static_cast<int>(net_n)) != rnets.end())
                remotes.push_back(pin.part);
        }
        for (const std::size_t remote : remotes) {
            std::size_t best_crossed = 0;
            double best_span = 0.0;
            Point best_rp{}, best_rn{};
            if (!best_remote_diff_link(kernel, remote, *c_part_p, *c_part_n, net_p, net_n,
                                       best_crossed, best_span, best_rp, best_rn))
                continue;
            hard_cross += best_crossed;
            diff_span += best_span;
            ++links_evaluated;
            const __int128 pair_vx = static_cast<__int128>(c_part_p->x) + static_cast<__int128>(c_part_n->x) - body_x2;
            const __int128 pair_vy = static_cast<__int128>(c_part_p->y) + static_cast<__int128>(c_part_n->y) - body_y2;
            const __int128 rem_vx = static_cast<__int128>(best_rp.x) + static_cast<__int128>(best_rn.x) - body_x2;
            const __int128 rem_vy = static_cast<__int128>(best_rp.y) + static_cast<__int128>(best_rn.y) - body_y2;
            if (pair_vx * rem_vx + pair_vy * rem_vy < 0) ++flow_reversals;
        }
    }
    const std::size_t all_reversed =
        (pairs.size() >= 2 && links_evaluated >= 2 && flow_reversals == links_evaluated) ? 1 : 0;
    return DiffScore{all_reversed, hard_cross, flow_reversals, diff_span};
}

void collect_plane_targets(const Kernel& kernel, std::size_t target_part, int plane_net, std::vector<Box>& out) {
    if (kernel.parked(target_part)) return;
    const Problem& problem = kernel.problem();
    const Part& target = problem.parts[target_part];
    const Pose& pose = kernel.placement()[target_part];
    const Variant& variant = problem.footprints[target.footprint].on(pose.face);
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
        if (target.pad_nets[pad] == plane_net) out.push_back(placed(variant.pads[pad].box, pose.at, pose.turn));
    if (!target.via_sites.empty() && (problem.rules.via_net == plane_net || problem.rules.via_net == no_net)) {
        const auto mirrors = mirrors_across_x(problem.footprints[target.footprint]);
        if (pose.face == target.via_face || mirrors.has_value()) {
            const bool flipped = pose.face != target.via_face;
            const bool across_x = flipped && *mirrors;
            for (const Point& site : target.via_sites) {
                const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
                const Point at = placed(local, pose.at, pose.turn);
                out.push_back({at.x, at.y, at.x, at.y});
            }
        }
    }
}

Nm inductor_sw_gap(const Kernel& kernel, const TurnRules& rules, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    if (subject.part_class != PartClass::inductor || subject.pad_nets.size() != 2) return 0;
    const Pose& pose = kernel.placement()[part];
    const Variant& var = problem.footprints[subject.footprint].on(pose.face);
    if (var.pads.size() != 2) return 0;
    Nm total = 0;
    for (const PadGap* rule : rules.member_rules[part]) {
        if (!rule->path || kernel.parked(rule->anchor)) continue;
        const Part& ic = problem.parts[rule->anchor];
        if (ic.part_class != PartClass::integrated_circuit) continue;
        std::size_t sw_pad = 2;
        int sw_net = no_net;
        for (std::size_t p = 0; p < 2; ++p) {
            const int net = subject.pad_nets[p];
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category == Category::plane) continue;
            if (std::find(ic.pad_nets.begin(), ic.pad_nets.end(), net) == ic.pad_nets.end()) continue;
            if (sw_pad < 2) {
                sw_pad = 2;
                break;
            }
            sw_pad = p;
            sw_net = net;
        }
        if (sw_pad >= 2 || sw_net == no_net) continue;
        const Point sw_pt = placed(var.pads[sw_pad].centre, pose.at, pose.turn);
        const Pose& ic_pose = kernel.placement()[rule->anchor];
        const Variant& ic_var = problem.footprints[ic.footprint].on(ic_pose.face);
        double best = std::numeric_limits<double>::infinity();
        for (std::size_t p = 0; p < ic_var.pads.size() && p < ic.pad_nets.size(); ++p) {
            if (ic.pad_nets[p] != sw_net) continue;
            const Point ic_pt = placed(ic_var.pads[p].centre, ic_pose.at, ic_pose.turn);
            best = std::min(best, std::hypot(static_cast<double>(sw_pt.x - ic_pt.x),
                                             static_cast<double>(sw_pt.y - ic_pt.y)));
        }
        if (std::isfinite(best)) total += static_cast<Nm>(std::llround(best));
    }
    return total;
}

Nm return_gap_of(const Kernel& kernel, const TurnRules& rules, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    const Pose& pose = kernel.placement()[part];
    Nm total = inductor_sw_gap(kernel, rules, part);
    if (subject.pad_nets.size() == 2) {
        const int n0 = subject.pad_nets[0], n1 = subject.pad_nets[1];
        const bool p0 = n0 != no_net && problem.nets[static_cast<std::size_t>(n0)].category == Category::plane;
        const bool p1 = n1 != no_net && problem.nets[static_cast<std::size_t>(n1)].category == Category::plane;
        if (p0 != p1) {
            const std::size_t ret_pad = p0 ? 0 : 1;
            const int plane_net = p0 ? n0 : n1;
            const int other_net = p0 ? n1 : n0;
            std::vector<Box> targets;
            if (rules.owner_of[part] && *rules.owner_of[part] != part)
                collect_plane_targets(kernel, *rules.owner_of[part], plane_net, targets);
            if (targets.empty() && other_net != no_net) {
                for (const Pin& pin : problem.nets[static_cast<std::size_t>(other_net)].pins)
                    if (pin.part != part) collect_plane_targets(kernel, pin.part, plane_net, targets);
            }
            if (!targets.empty()) {
                const Box ret_box = placed(problem.footprints[subject.footprint].on(pose.face).pads[ret_pad].box,
                                           pose.at, pose.turn);
                Nm best_sq = std::numeric_limits<Nm>::max();
                for (const Box& target : targets) best_sq = std::min(best_sq, squared_gap(ret_box, target));
                if (best_sq != std::numeric_limits<Nm>::max())
                    total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(best_sq))));
            }
        }
    }
    for (const PadGap* rule : rules.member_rules[part]) {
        if (kernel.parked(rule->anchor)) continue;
        const Nm sq = squared_pad_gap(problem, *rule, kernel.placement()[rule->anchor], pose);
        if (sq != std::numeric_limits<Nm>::max())
            total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(sq))));
    }
    for (const PadGap* rule : rules.anchor_rules[part]) {
        if (kernel.parked(rule->member)) continue;
        const Nm sq = squared_pad_gap(problem, *rule, pose, kernel.placement()[rule->member]);
        if (sq != std::numeric_limits<Nm>::max())
            total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(sq))));
    }
    return total;
}

std::optional<Point> nearest_ic_pad(const Kernel& kernel, std::size_t ic, const Net& net, Point from_pt) {
    if (kernel.parked(ic)) return std::nullopt;
    const Problem& problem = kernel.problem();
    const Pose& ic_pose = kernel.placement()[ic];
    const Variant& ic_var = problem.footprints[problem.parts[ic].footprint].on(ic_pose.face);
    std::optional<Point> best;
    double best_d = std::numeric_limits<double>::infinity();
    for (const Pin& pin : net.pins) {
        if (pin.part != ic) continue;
        const Point centre = placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn);
        const double dist = std::hypot(static_cast<double>(centre.x - from_pt.x),
                                       static_cast<double>(centre.y - from_pt.y));
        if (dist < best_d) {
            best_d = dist;
            best = centre;
        }
    }
    return best;
}

std::pair<std::size_t, double> local_loop_score(const Kernel& kernel, const TurnRules& rules, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    int net0 = no_net, net1 = no_net;
    if (subject.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : subject.pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        if (sig_nets.size() != 2) return {0, 0.0};
        net0 = sig_nets[0];
        net1 = sig_nets[1];
    } else if (subject.part_class == PartClass::capacitor || subject.part_class == PartClass::resistor) {
        if (subject.pad_nets.size() != 2) return {0, 0.0};
        net0 = subject.pad_nets[0];
        net1 = subject.pad_nets[1];
        if (net0 == no_net || net1 == no_net || net0 == net1) return {0, 0.0};
        if (problem.nets[static_cast<std::size_t>(net0)].category != Category::signal ||
            problem.nets[static_cast<std::size_t>(net1)].category != Category::signal)
            return {0, 0.0};
    } else {
        return {0, 0.0};
    }
    const Net& first_net = problem.nets[static_cast<std::size_t>(net0)];
    const Net& second_net = problem.nets[static_cast<std::size_t>(net1)];
    const auto c0 = pad_centroid(kernel, part, static_cast<std::size_t>(net0));
    const auto c1 = pad_centroid(kernel, part, static_cast<std::size_t>(net1));
    if (!c0 || !c1) return {0, 0.0};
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
    if (shared_ics.empty()) return {0, 0.0};
    std::size_t chosen = shared_ics.front();
    if (rules.owner_of[part] && std::find(shared_ics.begin(), shared_ics.end(), *rules.owner_of[part]) != shared_ics.end())
        chosen = *rules.owner_of[part];
    const auto ic0 = nearest_ic_pad(kernel, chosen, first_net, *c0);
    const auto ic1 = nearest_ic_pad(kernel, chosen, second_net, *c1);
    if (!ic0 || !ic1) return {0, 0.0};
    const double loop_euclid = std::hypot(static_cast<double>(c0->x - ic0->x), static_cast<double>(c0->y - ic0->y)) +
                               std::hypot(static_cast<double>(c1->x - ic1->x), static_cast<double>(c1->y - ic1->y));
    return {segments_hit(*c0, *ic0, *c1, *ic1) ? 1 : 0, loop_euclid};
}

bool is_hot_loop_cap(const Problem& problem, const TurnRules& rules, std::size_t part) {
    const auto kind = problem.parts[part].part_class;
    if (kind == PartClass::inductor) {
        for (const PadGap* rule : rules.member_rules[part])
            if (rule->path) return true;
        return problem.parts[part].field_source;
    }
    if (kind != PartClass::capacitor) return false;
    for (const PadGap* rule : rules.member_rules[part])
        if (rule->hot_tier == LoopTier::input_cap || rule->hot_tier == LoopTier::boot_cap ||
            rule->hot_tier == LoopTier::local_bypass || rule->hot_tier == LoopTier::output_cap)
            return true;
    if (rules.owner_of[part]) {
        const Part& own_part = problem.parts[*rules.owner_of[part]];
        if (own_part.field_source || (own_part.thermal_hot && own_part.fanout_pins > 2)) return true;
    }
    return false;
}

struct FacingScore {
    std::size_t bga_shadow = 0;
    std::size_t facing_away = 0;
    double xtal_span = 0.0;
};

struct ArrayFootprintBox {
    std::size_t part = 0;
    Face face = Face::top;
    Box pad_hull{};
};

std::vector<ArrayFootprintBox> collect_array_pad_hulls(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::vector<ArrayFootprintBox> out;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (kernel.parked(part)) continue;
        const Pose& pose = kernel.placement()[part];
        const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
        if (!detail::variant_is_true_2d_bga(var)) continue;
        std::optional<Box> hull;
        for (const PadShape& pad : var.pads) {
            if (pad.through) continue;
            const Box pb = placed(pad.box, pose.at, pose.turn);
            hull = hull ? united(*hull, pb) : pb;
        }
        if (hull) out.push_back({part, pose.face, *hull});
    }
    return out;
}

std::vector<int> collect_crystal_nets(const Kernel& kernel, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    std::vector<int> out;
    for (const int net_id : subject.pad_nets) {
        if (net_id == no_net) continue;
        const Net& net = problem.nets[static_cast<std::size_t>(net_id)];
        if (net.category != Category::signal) continue;
        if (std::find(out.begin(), out.end(), net_id) != out.end()) continue;
        for (const Pin& pin : net.pins) {
            if (pin.part == part || kernel.parked(pin.part)) continue;
            if (problem.parts[pin.part].part_class == PartClass::crystal) {
                out.push_back(net_id);
                break;
            }
        }
    }
    return out;
}

bool pad_hits_bga_shadow(const std::vector<ArrayFootprintBox>& bgas, std::size_t part,
                         Face face, Point pc, int out_x, int out_y) {
    const Nm margin = static_cast<Nm>(bga_shadow_margin_nm.value);
    const Box probe{
        std::min(pc.x, pc.x + static_cast<Nm>(out_x) * margin),
        std::min(pc.y, pc.y + static_cast<Nm>(out_y) * margin),
        std::max(pc.x, pc.x + static_cast<Nm>(out_x) * margin),
        std::max(pc.y, pc.y + static_cast<Nm>(out_y) * margin)};
    for (const ArrayFootprintBox& ab : bgas) {
        if (ab.part == part || ab.face == face) continue;
        if (probe.x1 >= ab.pad_hull.x0 && probe.x0 <= ab.pad_hull.x1 &&
            probe.y1 >= ab.pad_hull.y0 && probe.y0 <= ab.pad_hull.y1)
            return true;
    }
    return false;
}

FacingScore perimeter_facing_score(
    const Kernel& kernel, const std::vector<ArrayFootprintBox>& bgas, std::size_t part,
    const std::vector<std::pair<std::size_t, std::size_t>>& part_diff_pairs,
    const std::vector<int>& crystal_nets) {
    FacingScore score;
    if (part_diff_pairs.empty() && crystal_nets.empty()) return score;
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    if (subject.part_class != PartClass::integrated_circuit) return score;
    const Pose& pose = kernel.placement()[part];
    const Variant& var = problem.footprints[subject.footprint].on(pose.face);
    if (detail::variant_is_true_2d_bga(var)) return score;
    if (var.pads.size() > static_cast<std::size_t>(perimeter_ic_max_pads.value)) return score;
    const Box body = body_at(problem, part, pose);
    const Nm bcx = (body.x0 + body.x1) / 2;
    const Nm bcy = (body.y0 + body.y1) / 2;
    const Nm min_off = static_cast<Nm>(perimeter_edge_min_offset_nm.value);
    const auto is_diff = [&](int net_id) {
        for (const auto& [p, n] : part_diff_pairs)
            if (net_id == static_cast<int>(p) || net_id == static_cast<int>(n)) return true;
        return false;
    };
    const std::size_t limit = std::min(var.pads.size(), subject.pad_nets.size());
    for (std::size_t p = 0; p < limit; ++p) {
        const int net_id = subject.pad_nets[p];
        if (net_id == no_net || var.pads[p].through) continue;
        const bool crit_xtal = std::find(crystal_nets.begin(), crystal_nets.end(), net_id) != crystal_nets.end();
        if (!crit_xtal && !is_diff(net_id)) continue;
        const Point pc = placed(var.pads[p].centre, pose.at, pose.turn);
        const Nm dx = pc.x - bcx, dy = pc.y - bcy;
        if (std::max(std::abs(dx), std::abs(dy)) < min_off) continue;
        const int ox = std::abs(dx) >= std::abs(dy) ? (dx > 0 ? 1 : -1) : 0;
        const int oy = ox == 0 ? (dy > 0 ? 1 : -1) : 0;
        if (pad_hits_bga_shadow(bgas, part, pose.face, pc, ox, oy)) ++score.bga_shadow;
        if (!crit_xtal) continue;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net_id)].pins) {
            if (pin.part == part || kernel.parked(pin.part)) continue;
            if (problem.parts[pin.part].part_class != PartClass::crystal) continue;
            if (const auto cp = pad_centroid(kernel, pin.part, static_cast<std::size_t>(net_id))) {
                const __int128 dot = static_cast<__int128>(ox) * (cp->x - pc.x) +
                                     static_cast<__int128>(oy) * (cp->y - pc.y);
                if (dot < 0) ++score.facing_away;
                score.xtal_span += std::hypot(static_cast<double>(cp->x - pc.x),
                                              static_cast<double>(cp->y - pc.y));
            }
        }
    }
    return score;
}

struct TurnState {
    std::size_t shield = 0;
    FacingScore facing;
    DiffScore ds;
    std::size_t loop_cross = 0;
    double loop_euclid = 0.0;
    Nm pulled = 0;
    Nm routed = 0;
    Nm return_gap = 0;
    std::optional<Pose> pose;
};

TurnState measure_turn_state(Kernel& kernel, const TurnRules& rules,
                             const std::vector<ArrayFootprintBox>& bgas, std::size_t part,
                             const std::vector<std::pair<std::size_t, std::size_t>>& part_diff_pairs,
                             const std::vector<int>& crystal_nets, const Pose& candidate) {
    const auto [loop_cross, loop_euclid] = local_loop_score(kernel, rules, part);
    return {connector_shield_sightline_hits(kernel, part, candidate),
            perimeter_facing_score(kernel, bgas, part, part_diff_pairs, crystal_nets),
            diff_crossings(kernel, part, part_diff_pairs),
            loop_cross,
            loop_euclid,
            kernel.pulled_length(),
            kernel.routed_length(),
            return_gap_of(kernel, rules, part),
            candidate};
}

bool accept_nudged_turn(const TurnState& base, const TurnState& cand, bool hot_cap) {
    const bool shield_better = cand.shield < base.shield;
    const bool shadow_better = cand.shield <= base.shield && cand.facing.bga_shadow < base.facing.bga_shadow;
    const bool diff_better =
        cand.shield <= base.shield && cand.facing.bga_shadow <= base.facing.bga_shadow &&
        std::tie(cand.ds.all_reversed, cand.ds.hard_cross, cand.ds.flow_reversals, cand.facing.facing_away) <
            std::tie(base.ds.all_reversed, base.ds.hard_cross, base.ds.flow_reversals, base.facing.facing_away);
    const bool diff_ok =
        cand.shield <= base.shield && cand.facing.bga_shadow <= base.facing.bga_shadow &&
        std::tie(cand.ds.all_reversed, cand.ds.hard_cross, cand.ds.flow_reversals, cand.facing.facing_away) <=
            std::tie(base.ds.all_reversed, base.ds.hard_cross, base.ds.flow_reversals, base.facing.facing_away);
    const bool loop_better =
        base.loop_cross > 0 && diff_ok &&
        std::tie(cand.loop_cross, cand.loop_euclid) < std::tie(base.loop_cross, base.loop_euclid);
    const bool cap_better =
        hot_cap && diff_ok && cand.loop_cross <= base.loop_cross &&
        std::tie(cand.pulled, cand.routed, cand.return_gap) < std::tie(base.pulled, base.routed, base.return_gap);
    return shield_better || shadow_better || diff_better || loop_better || cap_better;
}

bool better_turn_state(const TurnState& cand, const TurnState& best) {
    return std::tie(cand.shield, cand.facing.bga_shadow, cand.ds.all_reversed, cand.ds.hard_cross,
                    cand.ds.flow_reversals, cand.facing.facing_away, cand.ds.diff_span, cand.facing.xtal_span,
                    cand.loop_cross, cand.loop_euclid, cand.pulled, cand.routed, cand.return_gap) <
           std::tie(best.shield, best.facing.bga_shadow, best.ds.all_reversed, best.ds.hard_cross,
                    best.ds.flow_reversals, best.facing.facing_away, best.ds.diff_span, best.facing.xtal_span,
                    best.loop_cross, best.loop_euclid, best.pulled, best.routed, best.return_gap);
}

std::vector<std::pair<std::size_t, std::size_t>> collect_part_diff_pairs(
    const Part& subject, const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    for (const auto& [net_p, net_n] : all_diff_pairs) {
        const bool has_p = std::find(subject.pad_nets.begin(), subject.pad_nets.end(), static_cast<int>(net_p)) !=
                           subject.pad_nets.end();
        const bool has_n = std::find(subject.pad_nets.begin(), subject.pad_nets.end(), static_cast<int>(net_n)) !=
                           subject.pad_nets.end();
        if (has_p && has_n) out.emplace_back(net_p, net_n);
    }
    return out;
}

bool turn_single_part(Kernel& kernel, const TurnRules& rules,
                      const std::vector<ArrayFootprintBox>& bgas,
                      const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
                      const std::vector<Point>& nudge_offsets, std::size_t part) {
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    if (subject.fixed || subject.edge || subject.pad_nets.size() < 2) return false;
    if (subject.pad_nets.size() == 2 && subject.pad_nets.front() == subject.pad_nets.back()) return false;
    const auto part_diff_pairs = collect_part_diff_pairs(subject, all_diff_pairs);
    const std::vector<int> crystal_nets =
        subject.part_class == PartClass::integrated_circuit ? collect_crystal_nets(kernel, part) : std::vector<int>{};
    const bool hot_cap = is_hot_loop_cap(problem, rules, part);
    const Pose base_pose = kernel.placement()[part];
    const TurnState base = measure_turn_state(kernel, rules, bgas, part, part_diff_pairs, crystal_nets, base_pose);
    TurnState best = base;
    best.pose.reset();
    const auto consider = [&](const Pose& candidate, bool is_nudged) {
        const TurnState cand = measure_turn_state(kernel, rules, bgas, part, part_diff_pairs, crystal_nets, candidate);
        if (is_nudged && !accept_nudged_turn(base, cand, hot_cap)) return;
        if (better_turn_state(cand, best)) best = cand;
    };
    for (int quarter = 1; quarter < turn_count; ++quarter) {
        Pose pose = base_pose;
        pose.turn = combined(base_pose.turn, static_cast<Turn>(quarter));
        if (kernel.move(part, pose)) {
            consider(pose, false);
            if (!kernel.move(part, base_pose)) kernel.force({{part, base_pose}});
        } else if (!part_diff_pairs.empty() || !crystal_nets.empty() || base.loop_cross > 0 || hot_cap || base.shield > 0) {
            for (const Point by : nudge_offsets) {
                if (by.x == 0 && by.y == 0) continue;
                Pose nudged = pose;
                nudged.at = shifted(base_pose.at, by);
                if (!kernel.move(part, nudged)) continue;
                consider(nudged, true);
                if (!kernel.move(part, base_pose)) kernel.force({{part, base_pose}});
                break;
            }
        }
    }
    if (subject.part_class == PartClass::inductor && hot_cap) {
        for (const Point by : nudge_offsets) {
            if (by.x == 0 && by.y == 0) continue;
            Pose nudged = base_pose;
            nudged.at = shifted(base_pose.at, by);
            if (!kernel.move(part, nudged)) continue;
            consider(nudged, true);
            if (!kernel.move(part, base_pose)) kernel.force({{part, base_pose}});
        }
    }
    return best.pose && kernel.move(part, *best.pose);
}

std::optional<Point> partner_pt_for_couple(const Problem& problem, const DiffPassiveCouple& couple,
                                           std::size_t self_pad, const Pose& pb) {
    const Part& part_b = problem.parts[couple.second];
    const Variant& var_b = problem.footprints[part_b.footprint].on(pb.face);
    if (self_pad == couple.first_pad && couple.second_pad < var_b.pads.size())
        return placed(var_b.pads[couple.second_pad].centre, pb.at, pb.turn);
    if (!couple.other_nets) return std::nullopt;
    return centroid_of_matching_pads(problem, couple.second, pb, static_cast<int>(couple.other_nets->second));
}

std::size_t count_couple_crosses(const Problem& problem, const DiffPassiveCouple& couple,
                                 const DiffPassiveCrossRef& base_ref, const Pose& pa, const Pose& pb) {
    DiffPassiveCrossRef ref = base_ref;
    for (auto& side : ref.sides) {
        const auto pt = partner_pt_for_couple(problem, couple, side.self_pad, pb);
        if (!pt) return 0;
        side.partner_pt = *pt;
    }
    return diff_passive_crosses(problem, ref, couple.first, pa);
}

std::size_t swap_diff_passive_couples(Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::size_t swapped = 0;
    for (const DiffPassiveCouple& couple : diff_pair_passive_couples(problem)) {
        const std::size_t a = couple.first, b = couple.second;
        const Part& part_a = problem.parts[a];
        const Part& part_b = problem.parts[b];
        if (kernel.parked(a) || kernel.parked(b) || !stage_detail::is_movable_non_edge(part_a, true) ||
            !stage_detail::is_movable_non_edge(part_b, true) || part_a.footprint != part_b.footprint)
            continue;
        const Pose pose_a = kernel.placement()[a], pose_b = kernel.placement()[b];
        if (pose_a.face != pose_b.face) continue;
        const DiffPassiveCrossRef base_ref = diff_passive_cross_ref(kernel, a, {couple});
        if (!base_ref.active()) continue;
        const std::size_t cross_before = count_couple_crosses(problem, couple, base_ref, pose_a, pose_b);
        if (cross_before == 0) continue;
        Pose cand_a = pose_b, cand_b = pose_a;
        if (couple.first_pad != couple.second_pad) {
            cand_a.turn = combined(cand_a.turn, Turn::half);
            cand_b.turn = combined(cand_b.turn, Turn::half);
        }
        if (count_couple_crosses(problem, couple, base_ref, cand_a, cand_b) >= cross_before) continue;
        const Snapshot before = kernel.snapshot();
        if (!kernel.move_many({{a, cand_a}, {b, cand_b}})) {
            kernel.restore(before);
            continue;
        }
        swapped += 2;
    }
    return swapped;
}

}

namespace stage_detail {

std::pair<std::size_t, Nm> turn_about(Kernel& kernel, Nm pitch) {
    if (!kernel.violations().empty()) return {0, 0};
    const Problem& problem = kernel.problem();
    const std::vector<std::pair<std::size_t, std::size_t>> all_diff_pairs = diff_pair_nets(problem);
    const TurnRules rules = build_turn_rules(problem);
    const std::vector<ArrayFootprintBox> bgas = collect_array_pad_hulls(kernel);
    std::size_t turned = 0;
    const Nm start = kernel.routed_length();
    const std::vector<Point> nudge_offsets =
        pitch > 0 ? seat_ring(pitch, static_cast<Nm>(constants::turn_nudge_reach.value), {0, 0}) : std::vector<Point>{};
    const std::size_t rounds = static_cast<std::size_t>(constants::turn_rounds.value);
    for (std::size_t round = 0; round < rounds; ++round) {
        std::size_t round_turned = 0;
        for (std::size_t part = 0; part < problem.parts.size(); ++part) {
            if (turn_single_part(kernel, rules, bgas, all_diff_pairs, nudge_offsets, part)) {
                ++turned;
                ++round_turned;
            }
        }
        if (round_turned == 0) break;
    }
    turned += swap_diff_passive_couples(kernel);
    return {turned, start - kernel.routed_length()};
}

}
}
