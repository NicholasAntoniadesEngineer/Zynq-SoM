#include "schgen/layout_stage.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace schgen::layout {
namespace {

Box pads_at(const Problem& problem, std::size_t part, const Pose& pose, const std::vector<std::size_t>& names) {
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::optional<Box> box;
    const auto add = [&](const Box& local) {
        const Box at = placed(local, pose.at, pose.turn);
        box = box ? united(*box, at) : at;
    };
    if (names.empty())
        for (const Box& local : variant.name_boxes) add(local);
    else
        for (const std::size_t name : names) add(variant.name_boxes[name]);
    if (!box) throw LayoutError("layout: " + problem.parts[part].reference + " has no pad to measure a heavy-current link from");
    return *box;
}

Point middle(const Box& box) { return {(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2}; }

double apart(Point first, Point second) {
    return std::hypot(static_cast<double>(first.x - second.x), static_cast<double>(first.y - second.y));
}

Nm on_grid(Nm value, Nm pitch) { return value - ((value % pitch) + pitch) % pitch; }

const std::vector<std::size_t>& names_of(const PadGap& rule, std::size_t part) { return part == rule.member ? rule.member_names : rule.anchor_names; }

std::size_t other_end(const PadGap& rule, std::size_t part) { return part == rule.member ? rule.anchor : rule.member; }

std::string millimetres(Nm value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << to_mm(value) << " mm";
    return out.str();
}

bool stays(const Part& item) { return item.fixed || item.connector || item.edge || item.module || item.corner; }

Side nearest_side(const Board& board, const Box& box) {
    const Point at = middle(box);
    const Box outline = board.outline();
    const std::array<std::pair<Nm, Side>, 4> reach{std::pair<Nm, Side>{at.y - outline.y0, Side::north}, {outline.y1 - at.y, Side::south},
                                                   {at.x - outline.x0, Side::west}, {outline.x1 - at.x, Side::east}};
    return std::min_element(reach.begin(), reach.end())->second;
}

struct Score {
    double sensed = 0, excess = 0, total = 0, orient = 0, orient_body = 0, spread = 0;
    bool operator<(const Score& other) const {
        return std::tie(sensed, excess, total, orient, orient_body, spread) <
               std::tie(other.sensed, other.excess, other.total, other.orient, other.orient_body, other.spread);
    }
};

constexpr NamedConstant unit_search_breadth{"unit_search_breadth", 24, "seats", "policy",
    "most legal seats tried per non-lead part in the sensing-cluster exact search once a feasible solution is known"};
constexpr NamedConstant unit_search_initial_breadth{"unit_search_initial_breadth", 48, "seats", "policy",
    "most legal seats tried per non-lead part in the sensing-cluster exact search before the first feasible solution is found"};
constexpr NamedConstant unit_search_nodes{"unit_search_nodes", 200000, "seats", "policy",
    "most candidate seats tested in the sensing-cluster exact search once a feasible solution is known"};
constexpr NamedConstant unit_search_max_nodes{"unit_search_max_nodes", 500000, "seats", "policy",
    "maximum candidate seats tested in the sensing-cluster exact search before declaring no feasible arrangement"};
constexpr NamedConstant heavy_path_track_min{"heavy_path_track_min", 2.0e6, "nm", "policy",
    "minimum outer-layer track width corresponding to 4.0 A on 1 oz copper for protecting heavy-current connector-to-fuse and connector-to-shunt path links"};
[[maybe_unused]] constexpr std::array path_unit_local_registry{
    unit_search_breadth, unit_search_initial_breadth, unit_search_nodes, unit_search_max_nodes, heavy_path_track_min};

std::optional<std::size_t> inductor_sw_slot(const Problem& problem, const PadGap& rule, std::size_t inductor,
                                            std::size_t ic, Face face) {
    const Part& ind_part = problem.parts[inductor];
    const Part& ic_part = problem.parts[ic];
    if (ind_part.part_class != PartClass::inductor || ic_part.part_class != PartClass::integrated_circuit ||
        face_neutral(problem, inductor))
        return std::nullopt;
    const Variant& ind_var = problem.footprints[ind_part.footprint].on(face);
    if (ind_var.name_boxes.size() != 2) return std::nullopt;
    const std::vector<std::size_t>& ind_names = names_of(rule, inductor);
    if (ind_names.size() == 1) return ind_names.front();
    std::array<bool, 2> shares{};
    for (std::size_t pad = 0; pad < ind_var.pads.size(); ++pad) {
        const int net = ind_part.pad_nets[pad];
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category == Category::plane) continue;
        if (std::find(ic_part.pad_nets.begin(), ic_part.pad_nets.end(), net) == ic_part.pad_nets.end()) continue;
        const auto found = std::find(ind_var.names.begin(), ind_var.names.end(), ind_var.pads[pad].name);
        if (found != ind_var.names.end()) {
            const auto slot = static_cast<std::size_t>(found - ind_var.names.begin());
            if (slot < 2) shares[slot] = true;
        }
    }
    if (shares[0] != shares[1]) return shares[0] ? std::size_t{0} : std::size_t{1};
    return std::nullopt;
}

struct PathWork {
    std::vector<std::size_t> group;
    std::vector<const PadGap*> rules;
    bool allow_exile = true;
    bool allow_fallback = true;
};

std::vector<PathWork> components_of_rules(std::size_t count, const std::vector<const PadGap*>& selected,
                                          bool allow_exile, bool allow_fallback) {
    std::vector<std::size_t> parent(count);
    for (std::size_t i = 0; i < count; ++i) parent[i] = i;
    const auto find = [&](std::size_t p) {
        while (parent[p] != p) p = parent[p] = parent[parent[p]];
        return p;
    };
    std::vector<char> used(count, 0);
    for (const PadGap* rule : selected) {
        used[rule->anchor] = used[rule->member] = 1;
        const std::size_t a = find(rule->anchor), b = find(rule->member);
        parent[std::max(a, b)] = std::min(a, b);
    }
    std::map<std::size_t, PathWork> by_root;
    for (std::size_t p = 0; p < count; ++p)
        if (used[p]) {
            PathWork& entry = by_root[find(p)];
            entry.group.push_back(p);
            entry.allow_exile = allow_exile;
            entry.allow_fallback = allow_fallback;
        }
    for (const PadGap* rule : selected) by_root[find(rule->anchor)].rules.push_back(rule);
    std::vector<PathWork> out;
    for (auto& [root, item] : by_root) out.push_back(std::move(item));
    return out;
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

std::vector<Box> turned_name_boxes(const Variant& var, Turn turn, const std::vector<std::size_t>& names) {
    std::vector<Box> boxes;
    if (names.empty()) {
        boxes.reserve(var.name_boxes.size());
        for (const Box& box : var.name_boxes) boxes.push_back(turned(box, turn));
    } else {
        boxes.reserve(names.size());
        for (const std::size_t name : names) boxes.push_back(turned(var.name_boxes[name], turn));
    }
    return boxes;
}

Nm fast_squared_gap(const std::vector<Box>& first_boxes, const std::vector<Box>& local_boxes, Point at) {
    Nm best = std::numeric_limits<Nm>::max();
    for (const Box& first : first_boxes)
        for (const Box& local : local_boxes)
            best = std::min(best, squared_gap(first, shifted(local, at)));
    return best;
}

bool pose_less(const Pose& a, const Pose& b) {
    return std::tie(a.at.x, a.at.y, a.turn, a.face) < std::tie(b.at.x, b.at.y, b.turn, b.face);
}

}

bool protected_heavy_link(const Problem& problem, const PadGap& rule) {
    if (!rule.path) return false;
    const Part& first = problem.parts[rule.anchor];
    const Part& second = problem.parts[rule.member];
    const auto is_connector = [](const Part& part) {
        return part.connector || part.part_class == PartClass::connector || part.part_class == PartClass::header;
    };
    const auto is_fuse_or_shunt = [](const Part& part) {
        return part.part_class == PartClass::fuse || part.part_class == PartClass::resistor;
    };
    const auto is_ic = [](const Part& part) { return part.part_class == PartClass::integrated_circuit; };
    const auto is_inductor = [](const Part& part) {
        return part.part_class == PartClass::inductor || part.field_source;
    };
    if (rule.track >= static_cast<Nm>(heavy_path_track_min.value) &&
        ((is_connector(first) && is_fuse_or_shunt(second)) || (is_connector(second) && is_fuse_or_shunt(first))))
        return true;
    return (is_ic(first) && is_inductor(second)) || (is_ic(second) && is_inductor(first));
}

PathSeating seat_path_units(Kernel& kernel, const SqueezeOptions& settings) {
    PathSeating seating;
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
    std::vector<const PadGap*> rules;
    std::vector<char> member(count, 0);
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.path) {
            rules.push_back(&rule);
            member[rule.member] = 1;
            if (!stays(problem.parts[rule.anchor])) member[rule.anchor] = 1;
        }
    if (rules.empty()) return seating;
    const Bundles clusters = bundle(problem);
    const std::vector<std::vector<std::size_t>> groups = path_groups(problem);
    const std::vector<NetOrder> orders = net_orders_of(problem);
    std::vector<char> protecting(count, 0);
    for (const NetOrder& rule : orders) protecting[rule.lead] = 1;
    const Nm pitch = settings.pitch;
    const Nm farthest = static_cast<Nm>(constants::wide_reach.value);
    const auto slides = static_cast<int>(constants::unit_slides.value);
    const Nm slide_pitch = static_cast<Nm>(constants::far_pitch.value);
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<Point> wide = seat_ring(slide_pitch, farthest, {0, 0});
    std::ostringstream text;
    text << std::fixed << std::setprecision(1);
    text << "HEAVY-CURRENT PATHS: " << rules.size() << " links in " << groups.size()
         << " paths, each composed as one unit on a cleared board and set in: its surface-mount parts on one face (the face any part is held to, else "
            "the face holding more of their courtyard area as handed over, top on a tie); composed outward from the parts that stay in place, the link "
            "whose current needs the widest track first, each part at the seat that first keeps every link within its reach and then shortens the "
            "track-weighted links; the parts each part owns seated by rule beside it; parts of the board in the way step aside. A path held at "
            "connectors on different edges is cut at the link whose current needs the narrowest track between them; a part its own subsystem's "
            "spread holds elsewhere leaves the unit with the links that join it\n";
    Problem trial_problem = problem;
    trial_problem.rules.dispersion_limit = std::numeric_limits<double>::infinity();
    Kernel trial_kernel(trial_problem, kernel.placement());
    Kernel* cursor = &kernel;
    std::deque<PathWork> work;
    for (const std::vector<std::size_t>& group : groups) {
        std::vector<char> in_group(count, 0);
        for (const std::size_t part : group) in_group[part] = 1;
        std::vector<const PadGap*> own_rules;
        for (const PadGap* rule : rules)
            if (in_group[rule->member]) own_rules.push_back(rule);
        work.push_back({group, std::move(own_rules), true, true});
    }
    while (!work.empty()) {
        cursor = &kernel;
        const PathWork item = std::move(work.front());
        work.pop_front();
        const std::vector<std::size_t>& group = item.group;
        const Face face = path_face(problem, kernel.placement(), group);
        std::vector<char> in_group(count, 0);
        for (const std::size_t part : group) in_group[part] = 1;
        const std::vector<const PadGap*>& own_rules = item.rules;
        Nm floor = std::numeric_limits<Nm>::max();
        for (const PadGap* rule : own_rules)
            if (rule->track > 0) floor = std::min(floor, rule->track);
        if (floor == std::numeric_limits<Nm>::max()) floor = 1;
        const auto weight = [&](const PadGap* rule) { return static_cast<double>(std::max(rule->track, floor)); };
        const auto senses = [&](const PadGap* rule) {
            return rule->track == 0 && member[rule->member] &&
                   std::none_of(own_rules.begin(), own_rules.end(), [&](const PadGap* other) { return other->track > 0 && (other->anchor == rule->member || other->member == rule->member); });
        };
        std::vector<char> own(count, 0);
        std::vector<std::size_t> holder(count, count);
        for (std::size_t part = 0; part < count; ++part) {
            if (member[part] || problem.ownership.empty()) continue;
            std::size_t at = part;
            for (std::size_t depth = 0; depth < count && problem.ownership[at].owner; ++depth) {
                at = *problem.ownership[at].owner;
                if (member[at]) {
                    own[part] = in_group[at];
                    holder[part] = at;
                    break;
                }
            }
        }
        const std::string name = problem.parts[group.front()].reference;
        std::vector<char> cut_rule(own_rules.size(), 0);
        std::string cuts;
        std::vector<std::size_t> ends;
        for (const std::size_t part : group)
            if (!member[part]) ends.push_back(part);
        for (bool cutting = true; cutting;) {
            cutting = false;
            for (std::size_t first = 0; first < ends.size() && !cutting; ++first)
                for (std::size_t second = first + 1; second < ends.size() && !cutting; ++second) {
                    const Side from = nearest_side(kernel.board(), gate_at(problem, ends[first], kernel.placement()[ends[first]]));
                    const Side to = nearest_side(kernel.board(), gate_at(problem, ends[second], kernel.placement()[ends[second]]));
                    if (from == to) continue;
                    std::vector<std::optional<std::size_t>> via(count);
                    std::vector<char> reached(count, 0);
                    std::deque<std::size_t> queue{ends[first]};
                    reached[ends[first]] = 1;
                    while (!queue.empty()) {
                        const std::size_t at = queue.front();
                        queue.pop_front();
                        for (std::size_t index = 0; index < own_rules.size(); ++index) {
                            const PadGap& rule = *own_rules[index];
                            if (cut_rule[index] || rule.track == 0 || (rule.anchor != at && rule.member != at)) continue;
                            const std::size_t next = other_end(rule, at);
                            if (reached[next] || (!member[next] && next != ends[second])) continue;
                            reached[next] = 1;
                            via[next] = index;
                            queue.push_back(next);
                        }
                    }
                    if (!reached[ends[second]]) continue;
                    std::optional<std::size_t> narrowest;
                    for (std::size_t at = ends[second]; via[at];) {
                        const std::size_t index = *via[at];
                        if (!protected_heavy_link(problem, *own_rules[index]) &&
                            (!narrowest || own_rules[index]->track < own_rules[*narrowest]->track))
                            narrowest = index;
                        at = other_end(*own_rules[index], at);
                    }
                    if (!narrowest) continue;
                    cut_rule[*narrowest] = 1;
                    cutting = true;
                    cuts += "    cut " + problem.parts[own_rules[*narrowest]->anchor].reference + " -> " + problem.parts[own_rules[*narrowest]->member].reference +
                            ": the narrowest track (" + millimetres(own_rules[*narrowest]->track) + ") between " + problem.parts[ends[first]].reference +
                            " on the " + side_name(from) + " edge and " + problem.parts[ends[second]].reference + " on the " + side_name(to) + " edge\n";
                }
        }
        std::map<std::string, std::size_t> share;
        for (const std::size_t part : group)
            if (member[part]) ++share[problem.parts[part].group];
        std::set<std::string> exiled;
        const Snapshot before = kernel.snapshot();
        std::vector<char> seated(count, 0), unit(count, 0), kept_own(count, 0);
        std::map<std::string, std::size_t> refusals;
        std::string failed, order_text;
        std::map<std::size_t, std::string> refused_at;
        std::map<std::size_t, std::size_t> sensed_with;
        std::set<std::string> dispersed;
        std::vector<std::size_t> group_relaxed_parts;
        const auto active = [&](std::size_t index) {
            const PadGap& rule = *own_rules[index];
            return !cut_rule[index] && !(member[rule.member] && exiled.count(problem.parts[rule.member].group)) &&
                   !(member[rule.anchor] && exiled.count(problem.parts[rule.anchor].group));
        };
        const auto lead_group = [&] {
            std::string lead;
            const PadGap* heaviest = nullptr;
            for (std::size_t index = 0; index < own_rules.size(); ++index) {
                const PadGap* rule = own_rules[index];
                if (!active(index) || member[rule->anchor]) continue;
                if (!heaviest || weight(rule) > weight(heaviest)) heaviest = rule;
            }
            if (heaviest) return problem.parts[heaviest->member].group;
            std::size_t most = 0;
            for (const auto& [subsystem, parts] : share)
                if (!exiled.count(subsystem) && parts > most) {
                    most = parts;
                    lead = subsystem;
                }
            return lead;
        };
        const auto score = [&](std::size_t part, const Pose& pose) {
            Score sum;
            for (std::size_t index = 0; index < own_rules.size(); ++index) {
                const PadGap* rule = own_rules[index];
                if (!active(index) || (rule->anchor != part && rule->member != part)) continue;
                const std::size_t peer = other_end(*rule, part);
                if (seated[peer]) {
                    const Pose& anchor = rule->anchor == part ? pose : cursor->placement()[rule->anchor];
                    const Pose& held = rule->member == part ? pose : cursor->placement()[rule->member];
                    const double gap = std::sqrt(static_cast<double>(squared_pad_gap(problem, *rule, anchor, held)));
                    if (senses(rule)) sum.sensed += std::max(0.0, gap - static_cast<double>(rule->reach));
                    else sum.excess += weight(rule) * std::max(0.0, gap - static_cast<double>(rule->reach));
                    sum.total += weight(rule) * gap;
                    const Pose& peer_pose = cursor->placement()[peer];
                    const std::optional<std::size_t> sw_slot = inductor_sw_slot(problem, *rule, part, peer, pose.face);
                    const std::optional<std::size_t> peer_sw = inductor_sw_slot(problem, *rule, peer, part, peer_pose.face);
                    if (sw_slot) {
                        const Point sw_mid = middle(pads_at(problem, part, pose, {*sw_slot}));
                        const Point other_mid = middle(pads_at(problem, part, pose, {1 - *sw_slot}));
                        const Point peer_pads_mid = middle(pads_at(problem, peer, peer_pose, names_of(*rule, peer)));
                        const Point peer_body_mid = middle(gate_at(problem, peer, peer_pose));
                        sum.orient += weight(rule) * apart(sw_mid, peer_pads_mid);
                        sum.orient_body += weight(rule) * (apart(sw_mid, peer_body_mid) - apart(other_mid, peer_body_mid));
                    } else if (peer_sw) {
                        const Point sw_mid = middle(pads_at(problem, peer, peer_pose, {*peer_sw}));
                        const Point other_mid = middle(pads_at(problem, peer, peer_pose, {1 - *peer_sw}));
                        const Point part_pads_mid = middle(pads_at(problem, part, pose, names_of(*rule, part)));
                        const Point part_body_mid = middle(gate_at(problem, part, pose));
                        sum.orient += weight(rule) * apart(sw_mid, part_pads_mid);
                        sum.orient_body += weight(rule) * (apart(sw_mid, part_body_mid) - apart(other_mid, part_body_mid));
                    }
                    continue;
                }
                const Point mine = middle(pads_at(problem, part, pose, names_of(*rule, part)));
                double nearest = std::numeric_limits<double>::max();
                for (std::size_t beyond = 0; beyond < own_rules.size(); ++beyond) {
                    const PadGap* next = own_rules[beyond];
                    if (beyond == index || !active(beyond) || (next->anchor != peer && next->member != peer)) continue;
                    const std::size_t far = other_end(*next, peer);
                    if (!seated[far] || far == part) continue;
                    nearest = std::min(nearest, apart(mine, middle(pads_at(problem, far, cursor->placement()[far], names_of(*next, far)))));
                }
                if (nearest < std::numeric_limits<double>::max()) sum.total += weight(rule) * nearest;
            }
            std::optional<Box> hull = gate_at(problem, part, pose);
            for (const std::size_t other : group)
                if (seated[other] && member[other]) hull = united(*hull, gate_at(problem, other, cursor->placement()[other]));
            sum.spread = static_cast<double>(hull->width()) * static_cast<double>(hull->height());
            return sum;
        };
        const auto refused = [&](std::size_t part, const Pose& pose) {
            for (const NetOrder& rule : orders) {
                if (!in_group[rule.anchor] || cursor->parked(rule.lead) || std::find(rule.rivals.begin(), rule.rivals.end(), part) == rule.rivals.end()) continue;
                if (net_order_met(problem, rule, cursor->placement(), part, &pose, nullptr)) continue;
                ++refusals["protection order of " + problem.parts[rule.lead].reference];
                return true;
            }
            const std::optional<Violation> found = cursor->seat_rejection(part, pose);
            if (!found) return false;
            ++refusals[std::string(breach_name(found->kind)) +
                       (found->other < count && found->other != part ? " " + problem.parts[found->other].reference : std::string())];
            if (found->kind == Breach::dispersion) dispersed.insert(problem.parts[part].group);
            return true;
        };
        struct Choice {
            Score score;
            Pose pose;
        };
        const auto beside = [&](std::size_t part, const PadGap& rule, std::vector<Choice>& found) {
            const std::size_t peer = other_end(rule, part);
            const Box pins = pads_at(problem, peer, cursor->placement()[peer], names_of(rule, peer));
            for (int turn = 0; turn < turn_count; ++turn) {
                const Box local = pads_at(problem, part, Pose{{0, 0}, static_cast<Turn>(turn), face}, names_of(rule, part));
                const Box body = placed(problem.footprints[problem.parts[part].footprint].on(face).gate_box, Point{0, 0}, static_cast<Turn>(turn));
                for (const Side side : {Side::west, Side::east, Side::north, Side::south})
                    for (int slide = -static_cast<int>(((side == Side::east || side == Side::west) ? body.height() : body.width()) / 2 / slide_pitch),
                             last = -slide;
                         slide <= last; ++slide)
                        for (Nm gap = 0, legal = -1; gap <= farthest; gap += pitch) {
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
                            const Pose pose{{on_grid(at.x, pitch), on_grid(at.y, pitch)}, static_cast<Turn>(turn), face};
                            if (refused(part, pose)) continue;
                            found.push_back({score(part, pose), pose});
                            if (legal < 0) legal = gap;
                            if (gap - legal >= static_cast<Nm>(slides) * slide_pitch) break;
                        }
            }
        };
        const std::vector<Point> centre_ring = seat_ring(slide_pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
        const auto between = [&](std::size_t part, std::vector<Choice>& found) {
            double x = 0, y = 0, sum = 0;
            for (std::size_t index = 0; index < own_rules.size(); ++index) {
                const PadGap* rule = own_rules[index];
                if (!active(index) || (rule->anchor != part && rule->member != part)) continue;
                const std::size_t peer = other_end(*rule, part);
                if (!seated[peer]) continue;
                const Point at = middle(pads_at(problem, peer, cursor->placement()[peer], names_of(*rule, peer)));
                x += weight(rule) * static_cast<double>(at.x);
                y += weight(rule) * static_cast<double>(at.y);
                sum += weight(rule);
            }
            if (sum == 0) return;
            const Point centre{static_cast<Nm>(x / sum), static_cast<Nm>(y / sum)};
            for (const Point by : centre_ring)
                for (int turn = 0; turn < turn_count; ++turn) {
                    const Pose pose{{on_grid(centre.x + by.x, pitch), on_grid(centre.y + by.y, pitch)}, static_cast<Turn>(turn), face};
                    if (refused(part, pose)) continue;
                    found.push_back({score(part, pose), pose});
                }
        };
        const auto collect = [&](std::size_t part) {
            std::vector<Choice> found;
            for (std::size_t index = 0; index < own_rules.size(); ++index) {
                const PadGap* rule = own_rules[index];
                if (!active(index) || (rule->anchor != part && rule->member != part) || !seated[other_end(*rule, part)]) continue;
                beside(part, *rule, found);
            }
            between(part, found);
            std::stable_sort(found.begin(), found.end(), [](const Choice& a, const Choice& b) { return a.score < b.score; });
            return found;
        };
        const auto choose = [&](std::size_t part) -> std::optional<Choice> {
            const std::vector<Choice> found = collect(part);
            if (found.empty()) return std::nullopt;
            std::vector<std::size_t> waiting, partners;
            const auto linked = [&](std::size_t first, std::size_t second, bool heavy) {
                for (std::size_t index = 0; index < own_rules.size(); ++index) {
                    const PadGap* rule = own_rules[index];
                    if (active(index) && (rule->track > 0) == heavy &&
                        ((rule->anchor == first && rule->member == second) || (rule->anchor == second && rule->member == first)))
                        return true;
                }
                return false;
            };
            for (std::size_t index = 0; index < own_rules.size(); ++index) {
                const PadGap* rule = own_rules[index];
                if (!active(index) || rule->track > 0 || (rule->anchor != part && rule->member != part)) continue;
                const std::size_t sensor = other_end(*rule, part);
                if (seated[sensor] || !member[sensor] || !unit[sensor]) continue;
                bool ready = true;
                std::vector<std::size_t> needed;
                for (std::size_t other = 0; other < own_rules.size(); ++other) {
                    const PadGap* tie = own_rules[other];
                    if (!active(other) || (tie->anchor != sensor && tie->member != sensor)) continue;
                    const std::size_t peer = other_end(*tie, sensor);
                    if (peer == part || seated[peer]) continue;
                    if (member[peer] && unit[peer] && linked(part, peer, true)) needed.push_back(peer);
                    else ready = false;
                }
                if (!ready || std::find(waiting.begin(), waiting.end(), sensor) != waiting.end()) continue;
                waiting.push_back(sensor);
                for (const std::size_t peer : needed)
                    if (std::find(partners.begin(), partners.end(), peer) == partners.end()) partners.push_back(peer);
            }
            if (waiting.empty()) return found.front();
            std::optional<Choice> best;
            Score best_joint;
            const std::size_t tried = std::min(found.size(), static_cast<std::size_t>(constants::unit_lookahead.value));
            for (std::size_t index = 0; index < tried; ++index) {
                if (!cursor->seat(part, found[index].pose)) continue;
                seated[part] = 1;
                Score joint = found[index].score;
                bool placeable = true;
                std::vector<std::size_t> trial;
                for (const std::size_t each : partners) {
                    const std::vector<Choice> seats = collect(each);
                    if (seats.empty() || !cursor->seat(each, seats.front().pose)) {
                        placeable = false;
                        break;
                    }
                    seated[each] = 1;
                    trial.push_back(each);
                    joint.excess += seats.front().score.excess;
                    joint.total += seats.front().score.total;
                }
                for (std::size_t at = 0; placeable && at < waiting.size(); ++at) {
                    const std::vector<Choice> seats = collect(waiting[at]);
                    if (seats.empty()) {
                        placeable = false;
                        break;
                    }
                    joint.excess += seats.front().score.excess;
                    joint.total += seats.front().score.total;
                }
                for (const std::size_t each : trial) {
                    cursor->park(each);
                    seated[each] = 0;
                }
                cursor->park(part);
                seated[part] = 0;
                if (placeable && (!best || joint < best_joint)) {
                    best = found[index];
                    best_joint = joint;
                }
            }
            return best ? best : std::optional<Choice>(found.front());
        };
        const auto first_seat = [&](std::size_t part) -> std::optional<Choice> {
            const Pose from = before.placement[part];
            for (const Nm reach : {static_cast<Nm>(constants::ring_limit.value), farthest})
                for (const Point by : seat_ring(reach == farthest ? slide_pitch : pitch, reach, {0, 0}))
                    for (int turn = 0; turn < turn_count; ++turn) {
                        const Pose pose{{on_grid(from.at.x + by.x, pitch), on_grid(from.at.y + by.y, pitch)},
                                        static_cast<Turn>((static_cast<int>(from.turn) + turn) % turn_count), face};
                        if (!refused(part, pose)) return Choice{{}, pose};
                    }
            return std::nullopt;
        };
        const auto ranked = [&] {
            std::vector<std::pair<std::size_t, std::string>> order;
            for (const auto& [cause, times] : refusals) order.emplace_back(times, cause);
            std::sort(order.rbegin(), order.rend());
            std::string named;
            for (std::size_t index = 0; index < order.size() && index < static_cast<std::size_t>(constants::refusals_named.value); ++index)
                named += (index == 0 ? " " : ", ") + order[index].second + " (" + std::to_string(order[index].first) + ")";
            return named;
        };
        const auto compose = [&]() -> bool {
            trial_kernel.restore(before);
            cursor = &trial_kernel;
            failed.clear();
            order_text.clear();
            sensed_with.clear();
            dispersed.clear();
            group_relaxed_parts.clear();
            for (std::size_t part = 0; part < count; ++part) {
                const bool kept = member[part] && in_group[part] && !exiled.count(problem.parts[part].group);
                unit[part] = kept;
                seated[part] = in_group[part] && !member[part];
            }
            for (std::size_t part = 0; part < count; ++part) {
                kept_own[part] = own[part] && unit[holder[part]];
                unit[part] = unit[part] || kept_own[part];
            }
            for (std::size_t part = 0; part < count; ++part)
                if (unit[part] && member[part] && !cursor->parked(part)) {
                    if (!cursor->movable_alone(part) && !cursor->release(part)) {
                        const bool owns_pour = std::any_of(problem.reserves.begin(), problem.reserves.end(),
                                                           [&](const Reserve& reserve) {
                                                               return reserve.pour && reserve.pour->owner == part;
                                                           });
                        if (owns_pour && (face_neutral(problem, part) || cursor->placement()[part].face == face)) {
                            seated[part] = 1;
                            unit[part] = 0;
                            continue;
                        }
                        failed = problem.parts[part].reference + " cannot be lifted from its reserved field";
                        return false;
                    }
                    cursor->park(part);
                }
            park_owned(*cursor, kept_own);
            std::vector<char> carried_net(problem.nets.size(), 0);
            for (std::size_t part = 0; part < count; ++part)
                if (unit[part] && member[part])
                    for (const int net : problem.parts[part].pad_nets)
                        if (net != no_net) carried_net[static_cast<std::size_t>(net)] = 1;
            for (const Tap& tap : problem.constraints.taps) {
                if (!carried_net[static_cast<std::size_t>(tap.net)] || cursor->parked(tap.part)) continue;
                if (!cursor->movable_alone(tap.part) && !cursor->release(tap.part)) continue;
                cursor->park(tap.part);
            }
            for (std::size_t part = 0; part < count; ++part)
                if (!unit[part] && !cursor->parked(part) && !stays(problem.parts[part]) && cursor->movable_alone(part) && !protecting[part]) cursor->park(part);
            for (const NetOrder& rule : orders) {
                if (!in_group[rule.anchor] || member[rule.anchor] || cursor->parked(rule.lead) || unit[rule.lead]) continue;
                if (std::none_of(rule.rivals.begin(), rule.rivals.end(), [&](std::size_t rival) { return unit[rival] != 0; })) continue;
                PadGap pin{rule.anchor, rule.lead, rule.anchor_names, 0, Sense::at_most, rule.source, true, false, 0};
                const Variant& variant = problem.footprints[problem.parts[rule.lead].footprint].top;
                for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
                    if (problem.parts[rule.lead].pad_nets[pad] == rule.net) {
                        const auto name = static_cast<std::size_t>(std::find(variant.names.begin(), variant.names.end(), variant.pads[pad].name) - variant.names.begin());
                        if (std::find(pin.member_names.begin(), pin.member_names.end(), name) == pin.member_names.end()) pin.member_names.push_back(name);
                    }
                if (!cursor->movable_alone(rule.lead) && !cursor->release(rule.lead)) {
                    failed = "the protection part " + problem.parts[rule.lead].reference + " cannot be lifted to be seated first on its net";
                    return false;
                }
                cursor->park(rule.lead);
                std::vector<Choice> found;
                beside(rule.lead, pin, found);
                std::optional<Pose> nearest;
                Nm closest = std::numeric_limits<Nm>::max();
                for (const Choice& seat : found) {
                    const Nm gap = squared_pad_gap(problem, pin, cursor->placement()[rule.anchor], seat.pose);
                    if (gap < closest) {
                        closest = gap;
                        nearest = seat.pose;
                    }
                }
                if (!nearest || !cursor->seat(rule.lead, *nearest)) {
                    failed = "the protection part " + problem.parts[rule.lead].reference + " found no seat first on its net at " + problem.parts[rule.anchor].reference;
                    return false;
                }
                unit[rule.lead] = 1;
            }
            const std::string lead = lead_group();
            bool started = std::any_of(group.begin(), group.end(), [&](std::size_t part) { return !member[part] || seated[part] != 0; });
            const auto clustered = [&](std::size_t due) -> bool {
                for (const std::size_t sensor : group) {
                    if (!member[sensor] || !unit[sensor] || seated[sensor]) continue;
                    std::vector<std::size_t> sensed;
                    bool pure = true;
                    for (std::size_t index = 0; index < own_rules.size(); ++index) {
                        const PadGap* rule = own_rules[index];
                        if (!active(index) || (rule->anchor != sensor && rule->member != sensor)) continue;
                        if (!senses(rule)) pure = false;
                        const std::size_t element = other_end(*rule, sensor);
                        if (std::find(sensed.begin(), sensed.end(), element) == sensed.end()) sensed.push_back(element);
                    }
                    if (!pure || sensed.size() < 2) continue;
                    std::vector<std::size_t> waiting;
                    for (const std::size_t element : sensed)
                        if (!seated[element]) waiting.push_back(element);
                    if (waiting.empty() || std::any_of(waiting.begin(), waiting.end(), [&](std::size_t element) { return !member[element] || !unit[element]; })) continue;
                    for (const std::size_t element : sensed) {
                        const PadGap* sense = nullptr;
                        for (const PadGap* rule : own_rules)
                            if (senses(rule) && rule->member == sensor && rule->anchor == element) sense = rule;
                        if (!sense) continue;
                        for (std::size_t index = 0; index < own_rules.size(); ++index) {
                            const PadGap* rule = own_rules[index];
                            if (!active(index) || rule->track == 0 || (rule->anchor != element && rule->member != element)) continue;
                            const std::vector<std::size_t>& landed = names_of(*rule, element);
                            const bool shares = std::any_of(landed.begin(), landed.end(), [&](std::size_t name) {
                                return std::find(sense->anchor_names.begin(), sense->anchor_names.end(), name) != sense->anchor_names.end();
                            });
                            const std::size_t peer = other_end(*rule, element);
                            if (shares && !seated[peer] && member[peer] && unit[peer] && std::find(waiting.begin(), waiting.end(), peer) == waiting.end())
                                waiting.push_back(peer);
                        }
                    }
                    std::vector<std::size_t> order;
                    std::vector<char> placed_now(count, 0);
                    for (bool grew = true, sensed_only = true; order.size() < waiting.size() && (grew || sensed_only);) {
                        if (!grew) sensed_only = false;
                        grew = false;
                        for (const std::size_t element : waiting) {
                            if (placed_now[element]) continue;
                            if (sensed_only && std::find(sensed.begin(), sensed.end(), element) == sensed.end()) continue;
                            const bool reached = std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
                                if (rule->track == 0 || (rule->anchor != element && rule->member != element)) return false;
                                const std::size_t peer = other_end(*rule, element);
                                return seated[peer] || placed_now[peer];
                            });
                            if (!reached) continue;
                            order.push_back(element);
                            placed_now[element] = 1;
                            grew = true;
                        }
                    }
                    if (order.size() != waiting.size() || order.empty() || std::find(waiting.begin(), waiting.end(), due) == waiting.end()) continue;
                    std::vector<std::size_t> leads;
                    for (const NetOrder& rule : orders) {
                        if (!unit[rule.lead] || !seated[rule.anchor] || member[rule.anchor]) continue;
                        const bool rivalled = std::any_of(rule.rivals.begin(), rule.rivals.end(), [&](std::size_t rival) {
                            return rival == sensor || std::find(order.begin(), order.end(), rival) != order.end();
                        });
                        if (rivalled && std::find(leads.begin(), leads.end(), rule.lead) == leads.end()) leads.push_back(rule.lead);
                    }
                    std::vector<Pose> lead_from;
                    for (const std::size_t lead : leads) {
                        lead_from.push_back(cursor->placement()[lead]);
                        cursor->park(lead);
                    }
                    std::vector<std::size_t> levels = leads;
                    levels.insert(levels.end(), order.begin(), order.end());
                    levels.push_back(sensor);
                    const auto pin_rule = [&](std::size_t lead) {
                        for (const NetOrder& rule : orders)
                            if (rule.lead == lead) {
                                PadGap pin{rule.anchor, rule.lead, rule.anchor_names, 0, Sense::at_most, rule.source, true, false, 0};
                                const Variant& variant = problem.footprints[problem.parts[lead].footprint].top;
                                for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
                                    if (problem.parts[lead].pad_nets[pad] == rule.net) {
                                        const auto name = static_cast<std::size_t>(std::find(variant.names.begin(), variant.names.end(), variant.pads[pad].name) - variant.names.begin());
                                        if (std::find(pin.member_names.begin(), pin.member_names.end(), name) == pin.member_names.end()) pin.member_names.push_back(name);
                                    }
                                return pin;
                            }
                        throw LayoutError("layout: " + problem.parts[lead].reference + " leads no protection order");
                    };
                    for (const std::size_t lead : leads) seated[lead] = 0;
                    const Box board_outline = cursor->board().outline();
                    const Box board_pad_limit = grown(board_outline, -problem.rules.edge_clearance);
                    const Box board_gate_limit = grown(board_outline, -problem.rules.edge_setback);
                    struct LevelRule {
                        const PadGap* rule = nullptr;
                        std::size_t peer = 0;
                        bool static_peer = false;
                        bool heavy = false;
                        bool sense = false;
                        double rule_weight = 0.0;
                        Nm reach_sq = 0;
                        std::array<Point, turn_count> local_mid{};
                        std::array<std::vector<Box>, turn_count> local_boxes;
                        std::vector<Box> static_peer_boxes;
                        Point static_peer_centre{};
                    };
                    struct LevelPrep {
                        std::size_t part = 0;
                        bool is_lead = false;
                        bool is_sensor = false;
                        bool is_edge = false;
                        bool has_pads = false;
                        bool all_peers_static = true;
                        std::optional<PadGap> lead_pin;
                        std::array<Box, turn_count> local_gate{};
                        std::array<Box, turn_count> local_pad_hull{};
                        std::vector<LevelRule> rules;
                        std::vector<Pose> static_grid;
                        std::vector<std::pair<double, Pose>> static_ranked;
                    };
                    std::vector<LevelPrep> preps(levels.size());
                    const auto pose_fits_board = [&](const LevelPrep& prep, const Pose& pose) {
                        const std::size_t t = static_cast<std::size_t>(pose.turn);
                        const Box gate = shifted(prep.local_gate[t], pose.at);
                        if (prep.has_pads && !inside(shifted(prep.local_pad_hull[t], pose.at), board_pad_limit))
                            return false;
                        if (!prep.is_edge && problem.rules.edge_setback > 0 && !inside(gate, board_gate_limit))
                            return false;
                        if (!prep.is_edge && !prep.has_pads && !inside(gate, board_outline)) return false;
                        return true;
                    };
                    for (std::size_t li = 0; li < levels.size(); ++li) {
                        LevelPrep& prep = preps[li];
                        prep.part = levels[li];
                        prep.is_lead = li < leads.size();
                        prep.is_sensor = prep.part == sensor;
                        const Part& item = problem.parts[prep.part];
                        prep.is_edge = item.edge.has_value();
                        const Variant& var = problem.footprints[item.footprint].on(face);
                        prep.has_pads = var.pad_hull.has_value();
                        for (int t = 0; t < turn_count; ++t) {
                            const Turn turn = static_cast<Turn>(t);
                            prep.local_gate[static_cast<std::size_t>(t)] = turned(var.gate_box, turn);
                            if (var.pad_hull) prep.local_pad_hull[static_cast<std::size_t>(t)] = turned(*var.pad_hull, turn);
                        }
                        if (prep.is_lead) {
                            prep.lead_pin = pin_rule(prep.part);
                            continue;
                        }
                        for (std::size_t index = 0; index < own_rules.size(); ++index) {
                            const PadGap* rule = own_rules[index];
                            if (!active(index) || (rule->anchor != prep.part && rule->member != prep.part)) continue;
                            const std::size_t peer = other_end(*rule, prep.part);
                            const bool static_peer = seated[peer] != 0;
                            bool earlier_level = false;
                            for (std::size_t prev = 0; prev < li; ++prev)
                                if (levels[prev] == peer) earlier_level = true;
                            if (!static_peer && !earlier_level) continue;
                            if (!static_peer) prep.all_peers_static = false;
                            LevelRule lr;
                            lr.rule = rule;
                            lr.peer = peer;
                            lr.static_peer = static_peer;
                            lr.heavy = rule->track > 0;
                            lr.sense = senses(rule) && rule->member == sensor;
                            lr.rule_weight = weight(rule);
                            lr.reach_sq = squared(rule->reach);
                            const std::vector<std::size_t>& part_names = names_of(*rule, prep.part);
                            for (int t = 0; t < turn_count; ++t) {
                                const Turn turn = static_cast<Turn>(t);
                                lr.local_mid[static_cast<std::size_t>(t)] =
                                    middle(pads_at(problem, prep.part, Pose{{0, 0}, turn, face}, part_names));
                                lr.local_boxes[static_cast<std::size_t>(t)] = turned_name_boxes(var, turn, part_names);
                            }
                            if (static_peer) {
                                const Pose& peer_pose = cursor->placement()[peer];
                                const std::vector<std::size_t>& peer_names = names_of(*rule, peer);
                                lr.static_peer_boxes = placed_name_boxes(problem, peer, peer_pose, peer_names);
                                lr.static_peer_centre = middle(pads_at(problem, peer, peer_pose, peer_names));
                                for (int t = 0; t < turn_count; ++t) {
                                    const Point local = lr.local_mid[static_cast<std::size_t>(t)];
                                    for (const Point by : centre_ring) {
                                        const Pose pose{{on_grid(lr.static_peer_centre.x + by.x - local.x, pitch),
                                                         on_grid(lr.static_peer_centre.y + by.y - local.y, pitch)},
                                                        static_cast<Turn>(t), face};
                                        if (pose_fits_board(prep, pose)) prep.static_grid.push_back(pose);
                                    }
                                }
                            }
                            prep.rules.push_back(std::move(lr));
                        }
                        std::sort(prep.static_grid.begin(), prep.static_grid.end(), pose_less);
                        prep.static_grid.erase(std::unique(prep.static_grid.begin(), prep.static_grid.end()),
                                               prep.static_grid.end());
                        if (prep.all_peers_static && !prep.is_sensor) {
                            prep.static_ranked.reserve(prep.static_grid.size());
                            for (const Pose& pose : prep.static_grid) {
                                const std::size_t t = static_cast<std::size_t>(pose.turn);
                                double added = 0.0;
                                for (const LevelRule& lr : prep.rules) {
                                    if (!lr.heavy) continue;
                                    added += lr.rule_weight *
                                             std::sqrt(static_cast<double>(
                                                 fast_squared_gap(lr.static_peer_boxes, lr.local_boxes[t], pose.at)));
                                }
                                prep.static_ranked.emplace_back(added, pose);
                            }
                            std::stable_sort(prep.static_ranked.begin(), prep.static_ranked.end(),
                                             [](const auto& a, const auto& b) { return a.first < b.first; });
                        }
                    }
                    std::optional<std::pair<double, std::vector<Pose>>> best;
                    std::vector<Pose> poses;
                    std::size_t tried = 0;
                    const std::size_t lead_breadth = static_cast<std::size_t>(constants::unit_lookahead.value);
                    const std::size_t non_lead_breadth = static_cast<std::size_t>(unit_search_breadth.value);
                    const std::size_t initial_breadth = static_cast<std::size_t>(unit_search_initial_breadth.value);
                    const std::size_t node_limit_best = static_cast<std::size_t>(unit_search_nodes.value);
                    const std::size_t node_limit_max = static_cast<std::size_t>(unit_search_max_nodes.value);
                    const std::function<void(std::size_t, double)> search = [&](std::size_t level, double sum) {
                        if (best && sum >= best->first) return;
                        if (tried >= (best ? node_limit_best : node_limit_max)) return;
                        if (level == levels.size()) {
                            if (!best || sum < best->first) best = std::make_pair(sum, poses);
                            return;
                        }
                        const LevelPrep& prep = preps[level];
                        const std::size_t part = prep.part;
                        if (prep.is_lead) {
                            const PadGap& pin = *prep.lead_pin;
                            std::vector<Choice> found;
                            beside(part, pin, found);
                            std::vector<std::pair<double, Pose>> seats;
                            seats.reserve(found.size());
                            for (const Choice& seat : found)
                                seats.emplace_back(
                                    static_cast<double>(squared_pad_gap(problem, pin, cursor->placement()[pin.anchor], seat.pose)),
                                    seat.pose);
                            std::stable_sort(seats.begin(), seats.end(),
                                             [](const auto& a, const auto& b) { return a.first < b.first; });
                            std::size_t taken = 0;
                            for (const auto& [added, pose] : seats) {
                                if (taken >= lead_breadth || tried >= (best ? node_limit_best : node_limit_max)) break;
                                if (best && sum >= best->first) break;
                                ++tried;
                                if (refused(part, pose) || !cursor->seat(part, pose)) continue;
                                ++taken;
                                seated[part] = 1;
                                poses.push_back(pose);
                                search(level + 1, sum);
                                poses.pop_back();
                                cursor->park(part);
                                seated[part] = 0;
                            }
                            return;
                        }
                        if (prep.all_peers_static && !prep.is_sensor) {
                            std::size_t taken = 0;
                            for (const auto& [added, pose] : prep.static_ranked) {
                                const std::size_t cap = best ? non_lead_breadth : initial_breadth;
                                if (taken >= cap || tried >= (best ? node_limit_best : node_limit_max)) break;
                                const double next = sum + added;
                                if (best && next >= best->first) break;
                                ++tried;
                                if (refused(part, pose) || !cursor->seat(part, pose)) continue;
                                ++taken;
                                seated[part] = 1;
                                poses.push_back(pose);
                                search(level + 1, next);
                                poses.pop_back();
                                cursor->park(part);
                                seated[part] = 0;
                            }
                            return;
                        }
                        std::vector<std::vector<Box>> peer_boxes(prep.rules.size());
                        std::vector<Pose> candidates = prep.static_grid;
                        for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
                            const LevelRule& lr = prep.rules[ri];
                            if (lr.static_peer) continue;
                            const Pose& peer_pose = cursor->placement()[lr.peer];
                            const std::vector<std::size_t>& peer_names = names_of(*lr.rule, lr.peer);
                            peer_boxes[ri] = placed_name_boxes(problem, lr.peer, peer_pose, peer_names);
                            const Point peer_centre = middle(pads_at(problem, lr.peer, peer_pose, peer_names));
                            for (int t = 0; t < turn_count; ++t) {
                                const Point local = lr.local_mid[static_cast<std::size_t>(t)];
                                for (const Point by : centre_ring) {
                                    const Pose pose{{on_grid(peer_centre.x + by.x - local.x, pitch),
                                                     on_grid(peer_centre.y + by.y - local.y, pitch)},
                                                    static_cast<Turn>(t), face};
                                    if (pose_fits_board(prep, pose)) candidates.push_back(pose);
                                }
                            }
                        }
                        std::sort(candidates.begin(), candidates.end(), pose_less);
                        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
                        if (prep.is_sensor) {
                            for (const Pose& pose : candidates) {
                                if (tried >= (best ? node_limit_best : node_limit_max)) break;
                                const std::size_t t = static_cast<std::size_t>(pose.turn);
                                bool sense_ok = true;
                                for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
                                    const LevelRule& lr = prep.rules[ri];
                                    if (!lr.sense) continue;
                                    const std::vector<Box>& pboxes = lr.static_peer ? lr.static_peer_boxes : peer_boxes[ri];
                                    if (fast_squared_gap(pboxes, lr.local_boxes[t], pose.at) > lr.reach_sq) {
                                        sense_ok = false;
                                        break;
                                    }
                                }
                                if (!sense_ok) continue;
                                ++tried;
                                if (refused(part, pose) || !cursor->seat(part, pose)) continue;
                                poses.push_back(pose);
                                best = std::make_pair(sum, poses);
                                poses.pop_back();
                                cursor->park(part);
                                return;
                            }
                            return;
                        }
                        std::vector<std::pair<double, Pose>> seats;
                        seats.reserve(candidates.size());
                        for (const Pose& pose : candidates) {
                            const std::size_t t = static_cast<std::size_t>(pose.turn);
                            double added = 0.0;
                            for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
                                const LevelRule& lr = prep.rules[ri];
                                if (!lr.heavy) continue;
                                const std::vector<Box>& pboxes = lr.static_peer ? lr.static_peer_boxes : peer_boxes[ri];
                                added += lr.rule_weight *
                                         std::sqrt(static_cast<double>(fast_squared_gap(pboxes, lr.local_boxes[t], pose.at)));
                            }
                            if (best && sum + added >= best->first) continue;
                            seats.emplace_back(added, pose);
                        }
                        std::stable_sort(seats.begin(), seats.end(),
                                         [](const auto& a, const auto& b) { return a.first < b.first; });
                        std::size_t taken = 0;
                        for (const auto& [added, pose] : seats) {
                            const std::size_t cap = best ? non_lead_breadth : initial_breadth;
                            if (taken >= cap || tried >= (best ? node_limit_best : node_limit_max)) break;
                            const double next = sum + added;
                            if (best && next >= best->first) break;
                            ++tried;
                            if (refused(part, pose) || !cursor->seat(part, pose)) continue;
                            ++taken;
                            seated[part] = 1;
                            poses.push_back(pose);
                            search(level + 1, next);
                            poses.pop_back();
                            cursor->park(part);
                            seated[part] = 0;
                        }
                    };
                    refusals.clear();
                    const auto started_at = std::chrono::steady_clock::now();
                    search(0, 0);
                    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_at).count();
                    if (!best) {
                        for (std::size_t index = 0; index < leads.size(); ++index) {
                            if (!cursor->seat(leads[index], lead_from[index]))
                                throw LayoutError("layout: " + problem.parts[leads[index]].reference + " cannot return to the seat it was taken from");
                            seated[leads[index]] = 1;
                        }
                        failed = "no arrangement of " + problem.parts[sensor].reference + " with the parts it senses at keeps every sense pin within its reach and every protection part first on its net; refused most often by" + ranked();
                        return false;
                    }
                    for (const std::size_t element : order) sensed_with[element] = sensor;
                    {
                        std::ostringstream note;
                        note << std::fixed << std::setprecision(1) << " [" << problem.parts[sensor].reference << " composed with the parts it senses at";
                        for (const std::size_t lead : leads) note << " and the protection part " << problem.parts[lead].reference;
                        note << " by exact search: " << tried << " seats tried in " << seconds << " s]";
                        order_text += note.str();
                    }
                    for (std::size_t index = 0; index < levels.size(); ++index) {
                        if (!cursor->seat(levels[index], best->second[index]))
                            throw LayoutError("layout: " + problem.parts[levels[index]].reference + " lost the seat its sensing cluster was composed at");
                        seated[levels[index]] = 1;
                        order_text += (order_text.empty() ? "" : ", ") + problem.parts[levels[index]].reference;
                    }
                    return true;
                }
                return false;
            };
            for (;;) {
                std::optional<std::size_t> part;
                const PadGap* next = nullptr;
                for (std::size_t index = 0; index < own_rules.size(); ++index) {
                    const PadGap* rule = own_rules[index];
                    if (!active(index) || seated[rule->anchor] == seated[rule->member]) continue;
                    if (next && std::make_tuple(senses(rule), weight(rule), -rule->reach) <= std::make_tuple(senses(next), weight(next), -next->reach)) continue;
                    next = rule;
                    part = seated[rule->anchor] ? rule->member : rule->anchor;
                }
                if (part && clustered(*part)) continue;
                if (!failed.empty()) return false;
                std::optional<Choice> choice;
                refusals.clear();
                if (part) {
                    choice = choose(*part);
                } else {
                    if (started) break;
                    started = true;
                    double heaviest = -1;
                    for (const std::size_t candidate : group) {
                        if (seated[candidate] || !unit[candidate] || problem.parts[candidate].group != lead) continue;
                        double sum = 0;
                        for (std::size_t index = 0; index < own_rules.size(); ++index)
                            if (active(index) && (own_rules[index]->anchor == candidate || own_rules[index]->member == candidate)) sum += weight(own_rules[index]);
                        if (sum > heaviest) {
                            heaviest = sum;
                            part = candidate;
                        }
                    }
                    if (!part) break;
                    choice = first_seat(*part);
                }
                if (!choice || !cursor->seat(*part, choice->pose)) {
                    failed = problem.parts[*part].reference + " has no legal seat on the " + (face == Face::top ? "top" : "rear") + " face within " +
                             std::to_string(static_cast<int>(to_mm(farthest))) + " mm of the part it links to; refused most often by" + ranked();
                    return false;
                }
                seated[*part] = 1;
                order_text += (order_text.empty() ? "" : ", ") + problem.parts[*part].reference;
                refused_at[*part] = ranked();
            }
            for (std::size_t round = 0; round < static_cast<std::size_t>(constants::unit_rounds.value); ++round) {
                bool moved = false;
                for (const std::size_t part : group) {
                    if (!member[part] || !seated[part] || !unit[part]) continue;
                    std::vector<std::size_t> moving{part};
                    for (std::size_t index = 0; index < own_rules.size(); ++index) {
                        const PadGap* rule = own_rules[index];
                        if (!active(index) || rule->track > 0 || (rule->anchor != part && rule->member != part)) continue;
                        const std::size_t sensor = other_end(*rule, part);
                        if (member[sensor] && seated[sensor] && unit[sensor] && std::find(moving.begin(), moving.end(), sensor) == moving.end())
                            moving.push_back(sensor);
                    }
                    const bool reorient_inductor =
                        problem.parts[part].part_class == PartClass::inductor && !face_neutral(problem, part) &&
                        std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
                            if (rule->anchor != part && rule->member != part) return false;
                            const std::size_t peer = other_end(*rule, part);
                            return inductor_sw_slot(problem, *rule, part, peer, face).has_value();
                        });
                    const auto excess = [&] {
                        std::tuple<double, double, double, double, double> sum{0, 0, 0, 0, 0};
                        for (const std::size_t each : moving) {
                            const Score now = score(each, cursor->placement()[each]);
                            std::get<0>(sum) += now.sensed;
                            std::get<1>(sum) += now.excess;
                            std::get<2>(sum) += now.total;
                            std::get<3>(sum) += now.orient;
                            std::get<4>(sum) += now.orient_body;
                        }
                        return sum;
                    };
                    const auto was = excess();
                    if (std::get<0>(was) == 0 && std::get<1>(was) == 0 && !reorient_inductor) continue;
                    std::vector<Pose> from;
                    for (const std::size_t each : moving) {
                        from.push_back(cursor->placement()[each]);
                        cursor->park(each);
                        seated[each] = 0;
                    }
                    const auto put = [&](std::size_t each, const Pose& pose) {
                        if (!cursor->seat(each, pose)) return false;
                        seated[each] = 1;
                        return true;
                    };
                    const std::optional<Choice> lead = choose(part);
                    bool whole = lead && put(part, lead->pose);
                    for (std::size_t index = 1; whole && index < moving.size(); ++index) {
                        const std::vector<Choice> found = collect(moving[index]);
                        whole = !found.empty() && put(moving[index], found.front().pose);
                    }
                    const auto now = excess();
                    const bool less_excess = std::tie(std::get<0>(now), std::get<1>(now)) <
                                             std::tie(std::get<0>(was), std::get<1>(was));
                    const bool same_excess = std::tie(std::get<0>(now), std::get<1>(now)) ==
                                             std::tie(std::get<0>(was), std::get<1>(was));
                    const bool better_inductor = reorient_inductor && same_excess &&
                                                 std::tie(std::get<2>(now), std::get<3>(now), std::get<4>(now)) <
                                                     std::tie(std::get<2>(was), std::get<3>(was), std::get<4>(was));
                    const bool better = whole && (less_excess || better_inductor);
                    if (!better) {
                        for (const std::size_t each : moving)
                            if (seated[each]) {
                                cursor->park(each);
                                seated[each] = 0;
                            }
                        for (std::size_t index = 0; index < moving.size(); ++index)
                            if (!put(moving[index], from[index]))
                                throw LayoutError("layout: " + problem.parts[moving[index]].reference + " cannot return to the seat it was composed at");
                    }
                    moved = moved || better;
                }
                if (!moved) break;
            }
            for (std::size_t part = 0; part < count; ++part)
                if (unit[part] && member[part] && !seated[part]) {
                    unit[part] = 0;
                    for (std::size_t other = 0; other < count; ++other)
                        if (kept_own[other] && holder[other] == part) kept_own[other] = unit[other] = 0;
                }
            const ConstructReport rebuilt = construct_owned(*cursor, pitch, static_cast<Nm>(constants::construct_reach.value), false, &kept_own);
            if (!rebuilt.unseated.empty()) {
                failed = "the parts its parts own found no seat by rule beside them:";
                for (const std::string& left : rebuilt.unseated) failed += " " + left;
                for (const std::string& cause : rebuilt.causes) failed += "; " + cause;
                return false;
            }
            std::vector<Move> composed;
            for (std::size_t part = 0; part < count; ++part)
                if (unit[part] && !cursor->parked(part)) composed.push_back({part, cursor->placement()[part]});
            cursor = &kernel;
            kernel.restore(before);
            for (const Move& move : composed)
                if (!kernel.movable_alone(move.part)) kernel.release(move.part);
            if (!kernel.force(composed)) {
                failed = "the composed unit cannot carry the copper fields of its parts";
                return false;
            }
            const auto unit_breaches = [&] {
                std::vector<Violation> found;
                for (const Violation& violation : kernel.violations()) {
                    const bool touches = unit[violation.part] || (violation.other < count && unit[violation.other]);
                    if (touches && violation.kind != Breach::stub) found.push_back(violation);
                }
                return found;
            };
            const auto part_area = [&](std::size_t part, const Placement& place) {
                return area_mm2(gate_at(problem, part, place[part]));
            };
            const auto try_rehome = [&](std::size_t mover) -> bool {
                if (stays(problem.parts[mover])) return false;
                const auto& cluster = clusters.units[clusters.unit_of[mover]];
                const bool use_cluster = std::none_of(cluster.begin(), cluster.end(), [&](std::size_t p) {
                    return unit[p] || stays(problem.parts[p]);
                });
                const std::vector<std::size_t> target = use_cluster ? cluster : std::vector<std::size_t>{mover};
                const Snapshot snap = kernel.snapshot();
                bool free = true;
                for (const std::size_t p : target)
                    if (!kernel.parked(p) && !kernel.movable_alone(p) && !kernel.release(p)) {
                        free = false;
                        break;
                    }
                if (free && rehome(kernel, target)) return true;
                kernel.restore(snap);
                if (use_cluster && target.size() > 1) {
                    const Snapshot single_snap = kernel.snapshot();
                    if ((kernel.movable_alone(mover) || kernel.release(mover)) && rehome(kernel, {mover})) return true;
                    kernel.restore(single_snap);
                }
                return false;
            };
            for (;;) {
                for (bool stepped_any = true; stepped_any;) {
                    stepped_any = false;
                    std::vector<std::size_t> movers;
                    for (const Violation& violation : unit_breaches()) {
                        if (violation.kind == Breach::dispersion) {
                            dispersed.insert(problem.parts[violation.part].group);
                            continue;
                        }
                        const std::size_t mover = unit[violation.part] ? violation.other : violation.part;
                        if (mover >= count || unit[mover]) continue;
                        if (problem.parts[mover].part_class == PartClass::test_point && !kernel.parked(mover) &&
                            (kernel.movable_alone(mover) || kernel.release(mover))) {
                            kernel.park(mover);
                            stepped_any = true;
                            continue;
                        }
                        if (std::find(movers.begin(), movers.end(), mover) == movers.end()) movers.push_back(mover);
                    }
                    std::sort(movers.begin(), movers.end(), [&](std::size_t a, std::size_t b) {
                        const double area_a = part_area(a, kernel.placement());
                        const double area_b = part_area(b, kernel.placement());
                        if (area_a != area_b) return area_a < area_b;
                        if (problem.parts[a].fanout_pins != problem.parts[b].fanout_pins)
                            return problem.parts[a].fanout_pins < problem.parts[b].fanout_pins;
                        return a < b;
                    });
                    for (const std::size_t mover : movers) {
                        const Part& item = problem.parts[mover];
                        if (stays(item) || kernel.parked(mover)) continue;
                        if (!(kernel.movable_alone(mover) || kernel.release(mover))) continue;
                        if (steps_aside(kernel, mover, aside) || steps_aside(kernel, mover, wide)) stepped_any = true;
                    }
                }
                std::vector<std::size_t> rehome_movers;
                for (const Violation& violation : unit_breaches()) {
                    if (violation.kind == Breach::dispersion) continue;
                    const std::size_t mover = unit[violation.part] ? violation.other : violation.part;
                    if (mover >= count || unit[mover] || stays(problem.parts[mover]) || kernel.parked(mover)) continue;
                    if (std::find(rehome_movers.begin(), rehome_movers.end(), mover) == rehome_movers.end())
                        rehome_movers.push_back(mover);
                }
                std::sort(rehome_movers.begin(), rehome_movers.end(), [&](std::size_t a, std::size_t b) {
                    const double area_a = part_area(a, kernel.placement());
                    const double area_b = part_area(b, kernel.placement());
                    if (area_a != area_b) return area_a < area_b;
                    if (problem.parts[a].fanout_pins != problem.parts[b].fanout_pins)
                        return problem.parts[a].fanout_pins < problem.parts[b].fanout_pins;
                    return a < b;
                });
                bool rehomed_any = false;
                for (const std::size_t mover : rehome_movers)
                    if (try_rehome(mover)) rehomed_any = true;
                if (!rehomed_any) break;
            }
            const std::vector<Violation> remaining = unit_breaches();
            if (!remaining.empty()) {
                bool all_movable = true;
                std::vector<std::size_t> pileup;
                for (const Violation& violation : remaining) {
                    if (violation.kind == Breach::dispersion) {
                        all_movable = false;
                        break;
                    }
                    const std::size_t mover = unit[violation.part] ? violation.other : violation.part;
                    if (mover >= count || unit[mover] || stays(problem.parts[mover])) {
                        all_movable = false;
                        break;
                    }
                    if (std::find(pileup.begin(), pileup.end(), mover) == pileup.end()) pileup.push_back(mover);
                }
                if (all_movable && !pileup.empty()) {
                    const std::size_t base_count = pileup.size();
                    for (std::size_t idx = 0; idx < base_count; ++idx) {
                        const std::vector<char> under = owned_under(problem, pileup[idx]);
                        for (std::size_t other = 0; other < count; ++other)
                            if (under[other] && !unit[other] && !stays(problem.parts[other]) && !kernel.parked(other) &&
                                std::find(pileup.begin(), pileup.end(), other) == pileup.end())
                                pileup.push_back(other);
                    }
                    std::vector<char> in_pileup(count, 0);
                    for (const std::size_t p : pileup) in_pileup[p] = 1;
                    const auto vkey = [](const Violation& violation) {
                        return std::make_tuple(static_cast<int>(violation.kind),
                                               std::min(violation.part, violation.other),
                                               std::max(violation.part, violation.other));
                    };
                    std::set<std::tuple<int, std::size_t, std::size_t>> pre_other_breaches;
                    for (const Violation& violation : kernel.violations()) {
                        if (violation.kind == Breach::stub) continue;
                        const bool touches_unit = unit[violation.part] || (violation.other < count && unit[violation.other]);
                        const bool touches_pile = in_pileup[violation.part] || (violation.other < count && in_pileup[violation.other]);
                        if (!touches_unit && !touches_pile) pre_other_breaches.insert(vkey(violation));
                    }
                    const Snapshot pre_pileup = kernel.snapshot();
                    const Placement saved_poses = kernel.placement();
                    bool released_all = true;
                    for (const std::size_t p : pileup)
                        if (!kernel.parked(p) && !kernel.movable_alone(p) && !kernel.release(p)) {
                            released_all = false;
                            break;
                        }
                    if (released_all) {
                        for (const std::size_t p : pileup)
                            if (!kernel.parked(p)) kernel.park(p);
                        if (unit_breaches().empty()) {
                            const auto owner_in_pileup = [&](std::size_t p) {
                                return p < problem.ownership.size() && problem.ownership[p].owner &&
                                       in_pileup[*problem.ownership[p].owner];
                            };
                            std::sort(pileup.begin(), pileup.end(), [&](std::size_t a, std::size_t b) {
                                const int tier_a = owner_in_pileup(a) ? 1 : 0;
                                const int tier_b = owner_in_pileup(b) ? 1 : 0;
                                if (tier_a != tier_b) return tier_a < tier_b;
                                const double area_a = part_area(a, saved_poses);
                                const double area_b = part_area(b, saved_poses);
                                if (area_a != area_b) return area_a > area_b;
                                return a < b;
                            });
                            const auto primary_hold = [&](std::size_t p) -> const PadGap* {
                                const PadGap* best = nullptr;
                                for (const PadGap& rule : problem.constraints.pad_gaps) {
                                    if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
                                    if (rule.member != p || kernel.parked(rule.anchor)) continue;
                                    if (!best || rule.limit < best->limit) best = &rule;
                                }
                                if (best) return best;
                                for (const PadGap& rule : problem.constraints.pad_gaps) {
                                    if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
                                    if (rule.anchor != p || kernel.parked(rule.member)) continue;
                                    if (!best || rule.limit < best->limit) best = &rule;
                                }
                                return best;
                            };
                            const auto anchor_target = [&](std::size_t p, const Pose& orig) -> Point {
                                const PadGap* hold = primary_hold(p);
                                if (!hold) return orig.at;
                                const std::size_t peer = other_end(*hold, p);
                                const Pose& peer_pose = kernel.placement()[peer];
                                const Variant& variant = problem.footprints[problem.parts[peer].footprint].on(peer_pose.face);
                                if (variant.name_boxes.empty()) return orig.at;
                                return middle(pads_at(problem, peer, peer_pose, names_of(*hold, peer)));
                            };
                            const auto hold_gap = [&](std::size_t p, const PadGap* hold, const Pose& pose) -> Nm {
                                if (!hold) return 0;
                                const Pose& anchor_pose = hold->anchor == p ? pose : kernel.placement()[hold->anchor];
                                const Pose& member_pose = hold->member == p ? pose : kernel.placement()[hold->member];
                                return squared_pad_gap(problem, *hold, anchor_pose, member_pose);
                            };
                            const auto active_pad_gaps_ok = [&](std::size_t p, const Pose& pose) -> bool {
                                for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
                                    const PadGap& rule = problem.constraints.pad_gaps[ri];
                                    if (rule.anchor != p && rule.member != p) continue;
                                    const std::size_t peer = other_end(rule, p);
                                    if (peer != p && kernel.parked(peer)) continue;
                                    const Pose& anchor_pose = rule.anchor == p ? pose : kernel.placement()[rule.anchor];
                                    const Pose& member_pose = rule.member == p ? pose : kernel.placement()[rule.member];
                                    const Nm sq = squared_pad_gap(problem, rule, anchor_pose, member_pose);
                                    const Nm lim = kernel.pad_gap_limit(ri);
                                    if (rule.sense == Sense::at_least) {
                                        if (sq < squared(lim)) return false;
                                    } else {
                                        if (sq > squared(lim)) return false;
                                    }
                                }
                                return true;
                            };
                            const auto evict_and_seat_parked = [&](std::size_t p, const Pose& orig, bool minimize_anchor_gap) -> bool {
                                const Part& item = problem.parts[p];
                                const Footprint& fp = problem.footprints[item.footprint];
                                const Face other = opposite(orig.face);
                                const bool can_other = !item.fixed && fp.flippable && (other == Face::top || !item.top_only);
                                const Point target = minimize_anchor_gap ? anchor_target(p, orig) : orig.at;
                                const PadGap* hold = minimize_anchor_gap ? primary_hold(p) : nullptr;
                                const std::size_t max_tries = static_cast<std::size_t>(constants::evict_tries.value);
                                const std::size_t max_blockers = static_cast<std::size_t>(constants::clear_crowd_cap.value);
                                const int small_limit = static_cast<int>(constants::small_pins.value);
                                const auto is_evictable = [&](const Violation& rej) {
                                    if (rej.kind == Breach::contract || rej.kind == Breach::group_bound || rej.kind == Breach::dispersion)
                                        return false;
                                    const std::size_t b = rej.part == p ? rej.other : rej.part;
                                    if (b >= count || b == p || unit[b] || in_pileup[b] || kernel.parked(b)) return false;
                                    const Part& bp = problem.parts[b];
                                    return !stays(bp) && bp.fanout_pins <= small_limit &&
                                           (kernel.movable_alone(b) || kernel.releasable(b));
                                };
                                const auto reseat_bystander = [&](std::size_t b, const Pose& orig_b) -> bool {
                                    const Part& bp = problem.parts[b];
                                    const Footprint& bfp = problem.footprints[bp.footprint];
                                    const Face alt = opposite(orig_b.face);
                                    const bool can_alt = !bp.fixed && bfp.flippable && (alt == Face::top || !bp.top_only);
                                    for (const std::vector<Point>* ring : {&aside, &wide}) {
                                        for (const Point by : *ring) {
                                            for (const Face f : {orig_b.face, alt}) {
                                                if (f != orig_b.face && !can_alt) continue;
                                                for (int q = 0; q < turn_count; ++q) {
                                                    const Pose pose{shifted(orig_b.at, by), combined(orig_b.turn, static_cast<Turn>(q)), f};
                                                    if (kernel.crowds_escape(b, pose)) continue;
                                                    if (kernel.seat(b, pose)) return true;
                                                }
                                            }
                                        }
                                    }
                                    return false;
                                };
                                std::size_t tries = 0;
                                const auto try_evict_pose = [&](const Pose& pose) -> bool {
                                    if (tries >= max_tries) return false;
                                    if (kernel.crowds_escape(p, pose) || !active_pad_gaps_ok(p, pose)) return false;
                                    const auto initial = kernel.seat_rejection(p, pose);
                                    if (!initial) return kernel.seat(p, pose);
                                    if (!is_evictable(*initial)) return false;
                                    ++tries;
                                    const Snapshot snap = kernel.snapshot();
                                    std::vector<std::pair<std::size_t, Pose>> evicted;
                                    bool cleared = false;
                                    for (std::size_t step = 0; step < max_blockers; ++step) {
                                        const auto rej = kernel.seat_rejection(p, pose);
                                        if (!rej) {
                                            cleared = true;
                                            break;
                                        }
                                        if (!is_evictable(*rej)) break;
                                        const std::size_t b = rej->part == p ? rej->other : rej->part;
                                        if (!kernel.movable_alone(b) && !kernel.release(b)) break;
                                        evicted.emplace_back(b, kernel.placement()[b]);
                                        kernel.park(b);
                                    }
                                    if (!cleared && !kernel.seat_rejection(p, pose)) cleared = true;
                                    bool ok = cleared && kernel.seat(p, pose);
                                    for (std::size_t idx = 0; ok && idx < evicted.size(); ++idx)
                                        ok = reseat_bystander(evicted[idx].first, evicted[idx].second) &&
                                             !kernel.breach(evicted[idx].first).has_value();
                                    if (ok && !kernel.breach(p).has_value()) return true;
                                    kernel.restore(snap);
                                    return false;
                                };
                                if (!minimize_anchor_gap && try_evict_pose(orig)) return true;
                                for (const std::vector<Point>* ring : {&aside, &wide}) {
                                    if (tries >= max_tries) break;
                                    for (const Point by : *ring) {
                                        if (tries >= max_tries) break;
                                        const Point at = minimize_anchor_gap
                                                             ? Point{on_grid(target.x + by.x, pitch), on_grid(target.y + by.y, pitch)}
                                                             : shifted(orig.at, by);
                                        for (const Face face : {orig.face, other}) {
                                            if (face != orig.face && !can_other) continue;
                                            if (minimize_anchor_gap && hold) {
                                                std::array<std::pair<Nm, Pose>, turn_count> turns;
                                                for (int q = 0; q < turn_count; ++q) {
                                                    const Pose pose{at, combined(orig.turn, static_cast<Turn>(q)), face};
                                                    turns[static_cast<std::size_t>(q)] = {hold_gap(p, hold, pose), pose};
                                                }
                                                std::stable_sort(turns.begin(), turns.end(),
                                                                 [](const auto& a, const auto& b) { return a.first < b.first; });
                                                for (const auto& [g, pose] : turns) {
                                                    (void)g;
                                                    if (try_evict_pose(pose)) return true;
                                                    if (tries >= max_tries) break;
                                                }
                                            } else {
                                                for (int q = 0; q < turn_count; ++q) {
                                                    const Pose pose{at, combined(orig.turn, static_cast<Turn>(q)), face};
                                                    if (try_evict_pose(pose)) return true;
                                                    if (tries >= max_tries) break;
                                                }
                                            }
                                        }
                                    }
                                }
                                return false;
                            };
                            const auto seat_parked = [&](std::size_t p, const Pose& orig, bool minimize_anchor_gap) -> bool {
                                const Part& item = problem.parts[p];
                                const Footprint& fp = problem.footprints[item.footprint];
                                const Face other = opposite(orig.face);
                                const bool can_other = !item.fixed && fp.flippable && (other == Face::top || !item.top_only);
                                const PadGap* hold = minimize_anchor_gap ? primary_hold(p) : nullptr;
                                const Point target = minimize_anchor_gap ? anchor_target(p, orig) : orig.at;
                                const auto try_pose = [&](const Pose& pose) {
                                    return !kernel.crowds_escape(p, pose) && kernel.seat(p, pose);
                                };
                                const auto seat_best_turn = [&](Point at, Face face, const Box* check_outline) -> bool {
                                    if (!minimize_anchor_gap || !hold) {
                                        for (int quarter = 0; quarter < turn_count; ++quarter) {
                                            const Pose pose{at, combined(orig.turn, static_cast<Turn>(quarter)), face};
                                            if (check_outline && !inside(gate_at(problem, p, pose), *check_outline)) continue;
                                            if (try_pose(pose)) return true;
                                        }
                                        return false;
                                    }
                                    std::optional<Pose> best_pose;
                                    Nm best_gap = std::numeric_limits<Nm>::max();
                                    for (int quarter = 0; quarter < turn_count; ++quarter) {
                                        const Pose pose{at, combined(orig.turn, static_cast<Turn>(quarter)), face};
                                        if (check_outline && !inside(gate_at(problem, p, pose), *check_outline)) continue;
                                        if (kernel.crowds_escape(p, pose) || kernel.seat_rejection(p, pose).has_value()) continue;
                                        const Nm gap = hold_gap(p, hold, pose);
                                        if (!best_pose || gap < best_gap) {
                                            best_gap = gap;
                                            best_pose = pose;
                                        }
                                    }
                                    return best_pose && kernel.seat(p, *best_pose);
                                };
                                if (!minimize_anchor_gap) {
                                    if (try_pose(orig)) return true;
                                } else {
                                    if (seat_best_turn(orig.at, orig.face, nullptr)) return true;
                                }
                                for (const std::vector<Point>* ring : {&aside, &wide}) {
                                    for (const Point by : *ring) {
                                        const Point at = minimize_anchor_gap
                                                             ? Point{on_grid(target.x + by.x, pitch), on_grid(target.y + by.y, pitch)}
                                                             : shifted(orig.at, by);
                                        for (const Face face : {orig.face, other}) {
                                            if (face != orig.face && !can_other) continue;
                                            if (seat_best_turn(at, face, nullptr)) return true;
                                        }
                                    }
                                }
                                const Box outline = kernel.board().outline();
                                const Nm step = static_cast<Nm>(constants::rehome_pitch.value);
                                std::vector<std::pair<double, Point>> sites;
                                for (Nm x = on_grid(outline.x0, step); x <= outline.x1; x += step)
                                    for (Nm y = on_grid(outline.y0, step); y <= outline.y1; y += step) {
                                        const Point at{x, y};
                                        sites.emplace_back(apart(at, target), at);
                                    }
                                std::sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) {
                                    if (a.first != b.first) return a.first < b.first;
                                    return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
                                });
                                for (const auto& [dist, at] : sites) {
                                    (void)dist;
                                    for (const Face face : {orig.face, other}) {
                                        if (face != orig.face && !can_other) continue;
                                        if (seat_best_turn(at, face, &outline)) return true;
                                    }
                                }
                                return evict_and_seat_parked(p, orig, minimize_anchor_gap);
                            };
                            const auto reseat_pileup = [&](bool minimize_anchor_gap) {
                                for (const std::size_t p : pileup) {
                                    if (!kernel.parked(p)) continue;
                                    Pose orig = saved_poses[p];
                                    bool shifted_orig = false;
                                    if (p < problem.ownership.size() && problem.ownership[p].owner) {
                                        const std::size_t owner = *problem.ownership[p].owner;
                                        if (!kernel.parked(owner) &&
                                            kernel.placement()[owner].at != saved_poses[owner].at) {
                                            orig.at = shifted(orig.at,
                                                              {kernel.placement()[owner].at.x - saved_poses[owner].at.x,
                                                               kernel.placement()[owner].at.y - saved_poses[owner].at.y});
                                            shifted_orig = true;
                                        }
                                    }
                                    if (seat_parked(p, orig, minimize_anchor_gap)) continue;
                                    if (shifted_orig) seat_parked(p, saved_poses[p], minimize_anchor_gap);
                                }
                            };
                            const auto any_parked = [&] {
                                return std::any_of(pileup.begin(), pileup.end(),
                                                   [&](std::size_t p) { return kernel.parked(p); });
                            };
                            const auto current_board_span = [&] {
                                const Board& b = kernel.board();
                                return std::min(
                                    static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(b.width), static_cast<double>(b.height)))),
                                    static_cast<Nm>(constants::span_limit.value));
                            };
                            const Snapshot parked_snap = kernel.snapshot();
                            reseat_pileup(false);
                            std::vector<std::size_t> relaxed_rules;
                            std::vector<char> stuck_parts(count, 0);
                            bool used_relax = false;
                            if (any_parked()) {
                                for (const std::size_t p : pileup)
                                    if (kernel.parked(p)) stuck_parts[p] = 1;
                                std::vector<std::size_t> to_relax;
                                for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
                                    const PadGap& rule = problem.constraints.pad_gaps[ri];
                                    if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
                                    if (stuck_parts[rule.member] || stuck_parts[rule.anchor]) to_relax.push_back(ri);
                                }
                                if (!to_relax.empty()) {
                                    kernel.restore(parked_snap);
                                    const Nm board_span = current_board_span();
                                    for (const std::size_t ri : to_relax) {
                                        const PadGap& rule = problem.constraints.pad_gaps[ri];
                                        if (kernel.set_derived_hold(ri, std::max(rule.limit, board_span)))
                                            relaxed_rules.push_back(ri);
                                    }
                                    used_relax = !relaxed_rules.empty();
                                    reseat_pileup(used_relax);
                                }
                            }
                            for (std::size_t step = 0;
                                 step < static_cast<std::size_t>(constants::widen_steps.value) && any_parked(); ++step) {
                                for (const Side side : {Side::east, Side::south, Side::west, Side::north})
                                    if (!widen(kernel, settings, side, settings.first_step))
                                        open_side(kernel, settings, side, settings.first_step);
                                if (!relaxed_rules.empty()) {
                                    const Nm board_span = current_board_span();
                                    for (const std::size_t ri : relaxed_rules) {
                                        const PadGap& rule = problem.constraints.pad_gaps[ri];
                                        kernel.set_derived_hold(ri, std::max(rule.limit, board_span));
                                    }
                                }
                                reseat_pileup(used_relax);
                            }
                            bool side_effect = false;
                            for (const Violation& violation : kernel.violations()) {
                                if (violation.kind == Breach::stub) continue;
                                if (!pre_other_breaches.count(vkey(violation))) {
                                    side_effect = true;
                                    break;
                                }
                            }
                            const bool pile_clean = !any_parked() && unit_breaches().empty() && !side_effect &&
                                                    std::none_of(pileup.begin(), pileup.end(), [&](std::size_t p) {
                                                        return kernel.breach(p).has_value();
                                                    });
                            if (!pile_clean) {
                                kernel.restore(pre_pileup);
                            } else if (!relaxed_rules.empty()) {
                                const Nm slack = hold_policy().hold_slack;
                                for (const std::size_t ri : relaxed_rules) {
                                    const PadGap& rule = problem.constraints.pad_gaps[ri];
                                    const Nm tightened = std::max(
                                        rule.limit,
                                        std::max(rule.reach, pad_gap_length(problem, rule, kernel.placement())) + slack);
                                    kernel.set_derived_hold(ri, tightened);
                                    if (tightened > rule.limit) {
                                        for (const std::size_t endpoint : {rule.member, rule.anchor})
                                            if (stuck_parts[endpoint] &&
                                                std::find(group_relaxed_parts.begin(), group_relaxed_parts.end(), endpoint) ==
                                                    group_relaxed_parts.end())
                                                group_relaxed_parts.push_back(endpoint);
                                    }
                                }
                            }
                        } else {
                            kernel.restore(pre_pileup);
                        }
                    } else {
                        kernel.restore(pre_pileup);
                    }
                }
            }
            std::string blocked;
            std::size_t blocking_count = 0;
            const std::vector<Violation> final_breaches = unit_breaches();
            for (const Violation& violation : final_breaches) {
                if (violation.kind == Breach::dispersion) {
                    const std::string& group_name = problem.parts[violation.part].group;
                    dispersed.insert(group_name);
                    if (item.allow_exile && group_name != lead && !exiled.count(group_name)) {
                        const bool has_exilable = std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
                            const bool touches = (member[rule->anchor] && problem.parts[rule->anchor].group == group_name) ||
                                                 (member[rule->member] && problem.parts[rule->member].group == group_name);
                            return touches && !protected_heavy_link(problem, *rule);
                        });
                        if (has_exilable) {
                            ++blocking_count;
                            blocked += (blocked.empty() ? " " : ", ") + std::string(breach_name(violation.kind)) +
                                       " at " + problem.parts[violation.part].reference;
                        }
                    }
                    continue;
                }
                ++blocking_count;
                const std::size_t mover = unit[violation.part] ? violation.other : violation.part;
                if (mover >= count || unit[mover]) {
                    blocked += (blocked.empty() ? " " : ", ") + std::string(breach_name(violation.kind)) + " at " +
                               problem.parts[violation.part].reference;
                } else {
                    blocked += (blocked.empty() ? " " : ", ") + problem.parts[mover].reference + " (" +
                               breach_name(violation.kind) + ")";
                }
            }
            if (blocking_count > 0) {
                failed = std::to_string(blocking_count) + " breaches at the composed unit that no part could step aside from:" + blocked;
                return false;
            }
            return true;
        };
        bool placed_unit = false;
        for (;;) {
            if (compose()) {
                placed_unit = true;
                break;
            }
            if (!item.allow_exile) break;
            const std::string lead = lead_group();
            bool widened = false;
            for (const std::string& subsystem : dispersed) {
                if (subsystem == lead) continue;
                const bool has_exilable = std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
                    const bool touches = (member[rule->anchor] && problem.parts[rule->anchor].group == subsystem) ||
                                         (member[rule->member] && problem.parts[rule->member].group == subsystem);
                    return touches && !protected_heavy_link(problem, *rule);
                });
                if (has_exilable && exiled.insert(subsystem).second) widened = true;
            }
            if (!widened) break;
        }
        std::ostringstream links;
        links << std::fixed << std::setprecision(1);
        std::vector<const PadGap*> deferred_rules;
        for (std::size_t index = 0; index < own_rules.size(); ++index) {
            const PadGap* rule = own_rules[index];
            const std::string pair = problem.parts[rule->anchor].reference + " -> " + problem.parts[rule->member].reference;
            if (!active(index)) {
                if (cut_rule[index]) {
                    if (placed_unit) seating.cut.emplace_back(rule->anchor, rule->member);
                    continue;
                }
                const bool ex_a = member[rule->anchor] && exiled.count(problem.parts[rule->anchor].group);
                const bool ex_m = member[rule->member] && exiled.count(problem.parts[rule->member].group);
                if (placed_unit && ((ex_a && ex_m) || protected_heavy_link(problem, *rule))) {
                    deferred_rules.push_back(rule);
                    continue;
                }
                if (placed_unit) seating.cut.emplace_back(rule->anchor, rule->member);
                const std::size_t away = ex_m ? rule->member : rule->anchor;
                cuts += "    cut " + pair + ": " + problem.parts[away].reference + " is held to its own subsystem (" + problem.parts[away].group +
                        ") by the spread allowed to a subsystem, so it stays where that subsystem placed it\n";
                continue;
            }
            if (cursor->parked(rule->anchor) || cursor->parked(rule->member)) {
                links << "    " << pair << ": not seated\n";
                continue;
            }
            const double gap = std::sqrt(static_cast<double>(squared_pad_gap(problem, *rule, cursor->placement()[rule->anchor], cursor->placement()[rule->member])));
            links << "    " << pair << ": " << to_mm(static_cast<Nm>(gap)) << " mm pad to pad"
                  << (gap > static_cast<double>(rule->reach) ? " (over its reach of " : " (reach ") << to_mm(rule->reach) << " mm)";
            const auto gave = rule->track > 0 && sensed_with.count(rule->member) && sensed_with.count(rule->anchor) ? sensed_with.find(rule->member) : sensed_with.end();
            if (gap > static_cast<double>(rule->reach) && gave != sensed_with.end())
                links << "; " << to_mm(static_cast<Nm>(gap - static_cast<double>(rule->reach))) << " mm beyond its reach, composed with the sense reach of "
                      << problem.parts[gave->second].reference << " put first";
            else if (gap > static_cast<double>(rule->reach) && refused_at.count(rule->member)) links << "; seats nearer refused most often by" << refused_at[rule->member];
            links << "\n";
        }
        if (placed_unit && !deferred_rules.empty()) {
            for (PathWork& sub : components_of_rules(count, deferred_rules, false, true)) {
                const bool has_protected = std::any_of(sub.rules.begin(), sub.rules.end(), [&](const PadGap* rule) {
                    return protected_heavy_link(problem, *rule);
                });
                if (has_protected && sub.rules.size() < own_rules.size()) {
                    work.push_back(std::move(sub));
                    continue;
                }
                for (const PadGap* rule : sub.rules) {
                    seating.cut.emplace_back(rule->anchor, rule->member);
                    const std::string pair = problem.parts[rule->anchor].reference + " -> " + problem.parts[rule->member].reference;
                    const std::size_t away = (member[rule->member] && exiled.count(problem.parts[rule->member].group)) ? rule->member : rule->anchor;
                    cuts += "    cut " + pair + ": " + problem.parts[away].reference + " is held to its own subsystem (" + problem.parts[away].group +
                            ") by the spread allowed to a subsystem, so it stays where that subsystem placed it\n";
                }
            }
        }
        if (!placed_unit) {
            if (item.allow_fallback) {
                std::vector<const PadGap*> protected_rules;
                for (std::size_t index = 0; index < own_rules.size(); ++index)
                    if (!cut_rule[index] && protected_heavy_link(problem, *own_rules[index]))
                        protected_rules.push_back(own_rules[index]);
                if (!protected_rules.empty() && protected_rules.size() < own_rules.size()) {
                    for (std::size_t index = 0; index < own_rules.size(); ++index)
                        if (!protected_heavy_link(problem, *own_rules[index])) {
                            const PadGap* rule = own_rules[index];
                            seating.cut.emplace_back(rule->anchor, rule->member);
                            cuts += "    cut " + problem.parts[rule->anchor].reference + " -> " + problem.parts[rule->member].reference +
                                    ": isolating protected heavy-current link after path composition failed\n";
                        }
                    for (PathWork& sub : components_of_rules(count, protected_rules, false, false))
                        work.push_back(std::move(sub));
                    cursor = &kernel;
                    kernel.restore(before);
                    text << cuts;
                    continue;
                }
            }
            const std::string composed = links.str();
            cursor = &kernel;
            kernel.restore(before);
            text << "  LEFT path through " << name << " where it was handed over: " << failed << "\n" << cuts << "  as composed when it was given up:\n" << composed;
            continue;
        }
        for (const std::size_t p : group_relaxed_parts)
            if (std::find(seating.relaxed_parts.begin(), seating.relaxed_parts.end(), p) == seating.relaxed_parts.end())
                seating.relaxed_parts.push_back(p);
        text << "  path through " << name << " (" << group.size() << " parts) on the " << (face == Face::top ? "top" : "rear") << " face, composed in the order "
             << order_text << "\n" << cuts << links.str();
    }
    seating.report = text.str();
    return seating;
}

}
