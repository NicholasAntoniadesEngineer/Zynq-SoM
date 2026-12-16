#include "schgen/route_branch.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>

namespace schgen::route {
namespace {

constexpr std::size_t unset = std::numeric_limits<std::size_t>::max();

struct Side {
    double fed = 0, drawn = 0;
};

}

std::vector<double> branch_amps(const std::vector<BranchNode>& nodes, const std::vector<std::vector<std::size_t>>& touching, BranchCluster state) {
    const std::size_t count = nodes.size();
    if (touching.size() != count) throw RouteError("route: a branch cluster states contacts for " + std::to_string(touching.size()) + " of its " + std::to_string(count) + " items");
    std::vector<double> value(count, 0);
    if (count == 0) return value;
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
        const auto is_shunted = [&](std::size_t member) {
            std::vector<std::size_t> inside;
            for (const std::size_t other : near[member]) {
                const auto it = std::lower_bound(block.members.begin(), block.members.end(), other);
                if (it == block.members.end() || *it != other) continue;
                const std::size_t j = static_cast<std::size_t>(it - block.members.begin());
                if (!peeled[j]) inside.push_back(other);
            }
            for (std::size_t one = 0; one < inside.size(); ++one)
                for (std::size_t other = one + 1; other < inside.size(); ++other)
                    if (!std::binary_search(near[inside[one]].begin(), near[inside[one]].end(), inside[other])) return false;
            return true;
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
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t member = block.members[i];
            if (!nodes[member].wire || peeled[i] || value[member] >= through) continue;
            if (!is_shunted(member)) value[member] = through;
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
