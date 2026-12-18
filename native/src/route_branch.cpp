#include "schgen/route_branch.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <string>

namespace schgen::route {
namespace {

constexpr std::size_t unset = std::numeric_limits<std::size_t>::max();

struct Side {
    double fed = 0, drawn = 0;
};

std::vector<std::vector<std::size_t>> build_near(std::size_t count, const std::vector<std::vector<std::size_t>>& touching) {
    std::vector<std::vector<std::size_t>> near(count);
    for (std::size_t one = 0; one < count; ++one)
        for (const std::size_t other : touching[one]) {
            if (other >= count) throw RouteError("route: a branch cluster names an item it does not hold");
            if (other == one) continue;
            near[one].push_back(other);
            near[other].push_back(one);
        }
    for (std::vector<std::size_t>& list : near) {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    return near;
}

std::size_t find_root(std::vector<std::size_t>& parent, std::size_t node) {
    while (parent[node] != node) {
        parent[node] = parent[parent[node]];
        node = parent[node];
    }
    return node;
}

void unite_sets(std::vector<std::size_t>& parent, std::size_t first, std::size_t second) {
    const std::size_t root_first = find_root(parent, first);
    const std::size_t root_second = find_root(parent, second);
    if (root_first != root_second) parent[root_second] = root_first;
}

}

void assign_via_gangs(const Board& board, const std::vector<const Item*>& items,
                      const std::vector<std::vector<std::size_t>>& touching,
                      std::vector<BranchNode>& nodes) {
    const std::size_t count = nodes.size();
    if (items.size() != count || touching.size() != count) {
        throw RouteError("route: via gang assignment received mismatched cluster sizes");
    }
    if (count == 0) return;
    for (BranchNode& node : nodes) node.gang = 0;
    const std::vector<std::vector<std::size_t>> near = build_near(count, touching);
    std::vector<std::size_t> piece_parent(count);
    std::iota(piece_parent.begin(), piece_parent.end(), std::size_t{0});
    for (std::size_t one = 0; one < count; ++one) {
        if (items[one] == nullptr || items[one]->kind == ItemKind::via) continue;
        for (const std::size_t other : near[one]) {
            if (other <= one || items[other] == nullptr || items[other]->kind == ItemKind::via) continue;
            unite_sets(piece_parent, one, other);
        }
    }
    std::vector<std::size_t> piece(count, unset);
    for (std::size_t i = 0; i < count; ++i) {
        if (items[i] != nullptr && items[i]->kind != ItemKind::via) piece[i] = find_root(piece_parent, i);
    }
    struct ViaCandidate {
        std::size_t index = 0;
        std::vector<std::size_t> sides;
        std::vector<std::size_t> pin_touch;
        Point center{};
        Nm drill = 0;
    };
    std::vector<ViaCandidate> vias;
    for (std::size_t u = 0; u < count; ++u) {
        if (items[u] == nullptr || items[u]->kind != ItemKind::via || nodes[u].boundless) continue;
        ViaCandidate cand;
        cand.index = u;
        for (const std::size_t nb : near[u]) {
            if (items[nb] == nullptr || items[nb]->kind == ItemKind::via) continue;
            cand.sides.push_back(piece[nb]);
            if (items[nb]->kind == ItemKind::pad && (nodes[nb].fed > 0 || nodes[nb].drawn > 0)) {
                cand.pin_touch.push_back(nb);
            }
        }
        std::sort(cand.sides.begin(), cand.sides.end());
        cand.sides.erase(std::unique(cand.sides.begin(), cand.sides.end()), cand.sides.end());
        if (cand.sides.size() < 2) continue;
        if (items[u]->shape.count > 0) {
            cand.center = items[u]->shape.core[0];
        } else {
            const Box bound = items[u]->shape.bound();
            cand.center = {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        }
        Nm default_drill = 0;
        if (items[u]->net != no_net && items[u]->net >= 0) {
            const std::size_t net_idx = static_cast<std::size_t>(items[u]->net);
            if (net_idx < board.nets.size()) {
                const std::size_t cls_idx = board.nets[net_idx].net_class;
                if (cls_idx < board.rules.classes.size()) {
                    const std::size_t via_idx = board.rules.classes[cls_idx].via;
                    if (via_idx < board.rules.vias.size()) default_drill = board.rules.vias[via_idx].drill;
                }
            }
        }
        cand.drill = items[u]->drill > 0 ? items[u]->drill : default_drill;
        vias.push_back(std::move(cand));
    }
    const std::size_t via_count = vias.size();
    if (via_count < 2) return;
    std::vector<std::size_t> via_parent(via_count);
    std::iota(via_parent.begin(), via_parent.end(), std::size_t{0});
    for (std::size_t i = 0; i < via_count; ++i) {
        for (std::size_t j = i + 1; j < via_count; ++j) {
            if (vias[i].sides != vias[j].sides || vias[i].pin_touch != vias[j].pin_touch) continue;
            const Nm pitch_base = std::max(vias[i].drill, vias[j].drill) + board.rules.hole_spacing;
            const double max_dist = constants::via_gang_pitch_mult.value * static_cast<double>(pitch_base);
            if (length_of(vias[i].center, vias[j].center) <= max_dist) {
                unite_sets(via_parent, i, j);
            }
        }
    }
    std::vector<std::size_t> cluster_size(via_count, 0);
    for (std::size_t i = 0; i < via_count; ++i) ++cluster_size[find_root(via_parent, i)];
    std::vector<std::size_t> gang_id_of(via_count, 0);
    std::size_t next_gang = 1;
    for (std::size_t i = 0; i < via_count; ++i) {
        const std::size_t r = find_root(via_parent, i);
        if (cluster_size[r] < 2) continue;
        if (gang_id_of[r] == 0) gang_id_of[r] = next_gang++;
        nodes[vias[i].index].gang = gang_id_of[r];
    }
}

std::vector<double> branch_amps(const std::vector<BranchNode>& nodes, const std::vector<std::vector<std::size_t>>& touching, BranchCluster state) {
    const std::size_t count = nodes.size();
    if (touching.size() != count) throw RouteError("route: a branch cluster states contacts for " + std::to_string(touching.size()) + " of its " + std::to_string(count) + " items");
    std::vector<double> value(count, 0);
    if (count == 0) return value;
    for (const BranchNode& node : nodes) {
        if (node.fed < 0 || node.drawn < 0) throw RouteError("route: a branch item states a negative fed or drawn current");
    }
    if (std::any_of(nodes.begin(), nodes.end(), [](const BranchNode& node) { return node.gang > 0; })) {
        std::vector<std::size_t> orig_to_c(count, unset);
        std::map<std::size_t, std::size_t> gang_slot;
        std::vector<BranchNode> c_nodes;
        c_nodes.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            std::size_t c_idx = unset;
            if (nodes[i].gang == 0) {
                c_idx = c_nodes.size();
                c_nodes.push_back(BranchNode{});
            } else {
                const auto [it, inserted] = gang_slot.emplace(nodes[i].gang, c_nodes.size());
                c_idx = it->second;
                if (inserted) c_nodes.push_back(BranchNode{});
            }
            orig_to_c[i] = c_idx;
            BranchNode& c_node = c_nodes[c_idx];
            c_node.fed += nodes[i].fed;
            c_node.drawn += nodes[i].drawn;
            c_node.boundless = c_node.boundless || nodes[i].boundless;
            c_node.wire = c_node.wire || nodes[i].wire;
            c_node.gang = 0;
        }
        const std::size_t c_count = c_nodes.size();
        std::vector<std::vector<std::size_t>> c_touching(c_count);
        for (std::size_t u = 0; u < count; ++u) {
            const std::size_t cu = orig_to_c[u];
            for (const std::size_t v : touching[u]) {
                if (v >= count) throw RouteError("route: a branch cluster names an item it does not hold");
                const std::size_t cv = orig_to_c[v];
                if (cu != cv) c_touching[cu].push_back(cv);
            }
        }
        const std::vector<double> c_val = branch_amps(c_nodes, c_touching, state);
        for (std::size_t i = 0; i < count; ++i) value[i] = c_val[orig_to_c[i]];
        return value;
    }
    const std::vector<std::vector<std::size_t>> near = build_near(count, touching);
    double fed = 0, drawn = 0, max_feed = 0;
    bool boundless = false;
    for (const BranchNode& node : nodes) {
        if (node.fed < 0 || node.drawn < 0) throw RouteError("route: a branch item states a negative fed or drawn current");
        fed += node.fed;
        drawn += node.drawn;
        max_feed = std::max(max_feed, node.fed);
        boundless = boundless || node.boundless;
    }
    const double ratio = drawn > 0 ? fed / drawn : 0;
    const double copies = std::round(ratio);
    const bool ored = drawn > 0 && copies >= constants::ored_sources_min.value &&
                      std::abs(ratio - copies) <= constants::balance_slack.value * copies &&
                      max_feed <= drawn * (1 + constants::balance_slack.value);
    const double whole = ored ? drawn : std::max(fed, drawn);
    if (whole <= 0) return value;
    if (state == BranchCluster::finished && !boundless && !ored && std::abs(fed - drawn) > constants::balance_slack.value * whole) return std::vector<double>(count, whole);
    std::vector<Side> own(count);
    Side total;
    for (std::size_t index = 0; index < count; ++index) {
        own[index] = nodes[index].boundless ? Side{whole, whole} : Side{nodes[index].fed, nodes[index].drawn};
        total.fed += own[index].fed;
        total.drawn += own[index].drawn;
    }
    const auto exchange = [&](Side part) {
        return std::max(0.0, std::min(whole, std::max(std::min(part.fed, total.drawn - part.drawn), std::min(part.drawn, total.fed - part.fed))));
    };
    std::vector<std::size_t> found(count, unset), low(count, unset), parent(count, unset), next(count, 0);
    std::vector<Side> below(count);
    std::vector<char> apart(count, 0);
    std::vector<std::vector<std::size_t>> children(count);
    struct Block {
        std::vector<std::size_t> members;
        std::size_t top = 0, child = 0;
    };
    std::vector<Block> blocks;
    std::vector<std::pair<std::size_t, std::size_t>> edges;
    std::vector<std::size_t> stack{0};
    std::size_t clock = 0;
    found[0] = low[0] = clock++;
    below[0] = own[0];
    while (!stack.empty()) {
        const std::size_t at = stack.back();
        if (next[at] < near[at].size()) {
            const std::size_t to = near[at][next[at]++];
            if (found[to] == unset) {
                parent[to] = at;
                found[to] = low[to] = clock++;
                below[to] = own[to];
                edges.emplace_back(at, to);
                stack.push_back(to);
            } else if (to != parent[at] && found[to] < found[at]) {
                low[at] = std::min(low[at], found[to]);
                edges.emplace_back(at, to);
            }
            continue;
        }
        stack.pop_back();
        const std::size_t up = parent[at];
        if (up == unset) continue;
        low[up] = std::min(low[up], low[at]);
        below[up].fed += below[at].fed;
        below[up].drawn += below[at].drawn;
        children[up].push_back(at);
        if (low[at] < found[up]) continue;
        apart[at] = 1;
        Block block;
        block.top = up;
        block.child = at;
        while (!edges.empty()) {
            const std::pair<std::size_t, std::size_t> edge = edges.back();
            edges.pop_back();
            block.members.push_back(edge.first);
            block.members.push_back(edge.second);
            if (edge.first == up && edge.second == at) break;
        }
        std::sort(block.members.begin(), block.members.end());
        block.members.erase(std::unique(block.members.begin(), block.members.end()), block.members.end());
        blocks.push_back(std::move(block));
    }
    if (std::any_of(found.begin(), found.end(), [](std::size_t time) { return time == unset; })) throw RouteError("route: a branch cluster is not one connected piece of copper");
    std::vector<char> cut(count, 0);
    std::vector<double> remainder(count, 0);
    for (std::size_t index = 0; index < count; ++index) {
        Side rest{total.fed - own[index].fed, total.drawn - own[index].drawn};
        std::size_t parts = 0;
        double most = 0;
        for (const std::size_t child : children[index]) {
            if (!apart[child]) continue;
            ++parts;
            most = std::max(most, exchange(below[child]));
            rest.fed -= below[child].fed;
            rest.drawn -= below[child].drawn;
        }
        if (parent[index] != unset && parts > 0) {
            ++parts;
            remainder[index] = exchange(rest);
            most = std::max(most, remainder[index]);
        }
        cut[index] = parts >= 2 ? 1 : 0;
        if (cut[index]) value[index] = most;
        if (!nodes[index].wire) value[index] = std::max(value[index], std::max(own[index].fed, own[index].drawn));
    }
    for (const Block& block : blocks) {
        if (block.members.size() < static_cast<std::size_t>(constants::ring_items.value)) continue;
        const std::size_t n = block.members.size();
        std::vector<Side> ext(n);
        std::size_t top_slot = n;
        Side others{};
        double sum_port = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t member = block.members[i];
            if (member == block.top) {
                top_slot = i;
                continue;
            }
            Side s = own[member];
            for (const std::size_t child : children[member])
                if (apart[child]) {
                    s.fed += below[child].fed;
                    s.drawn += below[child].drawn;
                }
            ext[i] = s;
            others.fed += s.fed;
            others.drawn += s.drawn;
            sum_port += exchange(s);
        }
        const Side top_ext{total.fed - others.fed, total.drawn - others.drawn};
        if (top_slot < n) ext[top_slot] = top_ext;
        sum_port += exchange(top_ext);
        const double through = std::min(whole, sum_port / constants::block_port_sides.value);
        std::vector<char> peeled(n, 0);
        const auto unpeeled_neighbors = [&](std::size_t member) {
            std::vector<std::size_t> inside;
            for (const std::size_t other : near[member]) {
                const auto it = std::lower_bound(block.members.begin(), block.members.end(), other);
                if (it == block.members.end() || *it != other) continue;
                const std::size_t j = static_cast<std::size_t>(it - block.members.begin());
                if (!peeled[j]) inside.push_back(other);
            }
            return inside;
        };
        const auto is_clique = [&](const std::vector<std::size_t>& inside) {
            for (std::size_t one = 0; one < inside.size(); ++one)
                for (std::size_t other = one + 1; other < inside.size(); ++other)
                    if (!std::binary_search(near[inside[one]].begin(), near[inside[one]].end(), inside[other])) return false;
            return true;
        };
        const auto is_shunted = [&](std::size_t member) {
            return is_clique(unpeeled_neighbors(member));
        };
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t i = 0; i < n; ++i) {
                if (peeled[i]) continue;
                const std::size_t member = block.members[i];
                if (!nodes[member].wire || ext[i].fed != 0.0 || ext[i].drawn != 0.0) continue;
                if (is_shunted(member)) {
                    peeled[i] = 1;
                    changed = true;
                }
            }
        }
        const std::vector<double> pre_block_value = value;
        const auto is_shunted_by_hub = [&](std::size_t member, std::size_t member_slot) {
            const std::vector<std::size_t> inside = unpeeled_neighbors(member);
            if (is_clique(inside)) return true;
            const bool zero_ext = ext[member_slot].fed == 0.0 && ext[member_slot].drawn == 0.0;
            for (const std::size_t hub : inside) {
                const bool touches_all = std::all_of(inside.begin(), inside.end(), [&](std::size_t u) {
                    return u == hub || std::binary_search(near[hub].begin(), near[hub].end(), u);
                });
                if (!touches_all) continue;
                if (!nodes[hub].wire) return true;
                if (zero_ext && pre_block_value[hub] >= through) return true;
                for (const std::size_t w : near[hub]) {
                    if (w == member) continue;
                    const auto it = std::lower_bound(block.members.begin(), block.members.end(), w);
                    if (it == block.members.end() || *it != w) continue;
                    const std::size_t j = static_cast<std::size_t>(it - block.members.begin());
                    if (!peeled[j] && !std::binary_search(inside.begin(), inside.end(), w)) return true;
                }
            }
            return false;
        };
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t member = block.members[i];
            if (!nodes[member].wire || peeled[i] || value[member] >= through) continue;
            if (!is_shunted_by_hub(member, i)) value[member] = through;
        }
    }
    return value;
}

bool stands_in_own_plane(const Board& board, const Item& item) {
    std::vector<Point> points;
    if (item.kind == ItemKind::track) {
        points.assign(item.shape.core.begin(), item.shape.core.begin() + static_cast<std::ptrdiff_t>(item.shape.count));
    } else {
        const Box bound = item.shape.bound();
        points.push_back({(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2});
    }
    for (std::size_t layer = item.first; layer <= item.last; ++layer)
        for (const Point at : points)
            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(at) == item.net) return true;
    return false;
}

BranchNode branch_node(const Board& board, const Item& item, std::size_t pads_named) {
    BranchNode node;
    node.wire = item.kind == ItemKind::track || item.kind == ItemKind::via;
    node.boundless = stands_in_own_plane(board, item);
    if (item.kind != ItemKind::pad || node.boundless || board.taps.count(item.owner) != 0) return node;
    const auto stated = board.pin_current.find(item.owner);
    if (stated == board.pin_current.end()) return node;
    if (pads_named == 0) throw RouteError("route: pin " + item.owner + " states a current but no pad of it is counted");
    const double share = stated->second / static_cast<double>(pads_named);
    (share > 0 ? node.fed : node.drawn) = std::abs(share);
    return node;
}

}
