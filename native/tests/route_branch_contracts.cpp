#include "schgen/route_branch.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace schgen::route;

constexpr double rounding = 1e-12;
constexpr double heavy = 2.0, light = 1.0, drawn_pad = 1.5;
constexpr std::size_t thirds = 3;

int checks = 0;

void require(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error("route branch contract failed: " + what);
}

bool near(double got, double wanted) { return std::abs(got - wanted) <= rounding; }

BranchNode source(double amps) { return {amps, 0, false, false}; }
BranchNode sink(double amps) { return {0, amps, false, false}; }
BranchNode idle() { return {0, 0, false, false}; }
BranchNode wire() { return {0, 0, false, true}; }
BranchNode plane_via() { return {0, 0, true, true}; }

void chains_carry_the_whole_current() {
    const std::vector<double> amps = branch_amps({source(heavy), wire(), sink(heavy)}, {{1}, {2}, {}}, BranchCluster::finished);
    require(near(amps[1], heavy), "a track between a source and a sink carries the whole current");
}

void dead_ends_carry_nothing() {
    const std::vector<BranchNode> nodes{source(heavy), wire(), sink(heavy), wire(), wire(), wire(), idle()};
    const std::vector<double> amps = branch_amps(nodes, {{1}, {2, 3}, {}, {4, 5}, {5}, {6}, {}}, BranchCluster::finished);
    require(near(amps[1], heavy), "the trunk of a chain with a dead end carries the whole current");
    require(near(amps[3], 0) && near(amps[4], 0) && near(amps[5], 0), "a dead end of short overlapping segments to a pad that draws nothing carries nothing");
    const std::vector<BranchNode> ear{source(heavy), wire(), sink(heavy), wire(), wire(), wire(), idle()};
    const std::vector<double> eared = branch_amps(ear, {{1}, {2}, {3, 4}, {4}, {5}, {6}, {}}, BranchCluster::finished);
    require(near(eared[1], heavy) && near(eared[3], 0) && near(eared[4], 0) && near(eared[5], 0),
            "a zero-current spur overlapping a loaded sink pad in a triangle carries nothing");
    const std::vector<BranchNode> shunted{source(heavy), wire(), sink(heavy), wire(), wire(), idle()};
    const std::vector<double> corner = branch_amps(shunted, {{1}, {2, 3}, {3}, {4}, {5}, {}}, BranchCluster::finished);
    require(near(corner[1], heavy) && near(corner[3], 0) && near(corner[4], 0),
            "a zero-current spur touching both a loaded trunk and the sink pad it already meets carries nothing");
}

void shared_trunks_carry_the_sum() {
    const std::vector<BranchNode> nodes{source(heavy), wire(), wire(), wire(), sink(light), sink(light)};
    const std::vector<double> amps = branch_amps(nodes, {{1}, {2, 3}, {3, 4}, {5}, {}, {}}, BranchCluster::finished);
    require(near(amps[1], heavy), "a trunk feeding two sinks carries both their currents");
    require(near(amps[2], light) && near(amps[3], light), "each branch from a shared trunk carries the current of its own sink");
}

void plane_vias_take_any_current() {
    const std::vector<double> amps = branch_amps({sink(drawn_pad), wire(), plane_via()}, {{1}, {2}, {}}, BranchCluster::finished);
    require(near(amps[1], drawn_pad), "a track from a pad to a via into its own plane carries the pad's current");
}

void parallel_tracks_are_each_asked_the_whole() {
    const std::vector<double> amps = branch_amps({source(heavy), wire(), wire(), sink(heavy)}, {{1, 2}, {3}, {3}, {}}, BranchCluster::finished);
    require(near(amps[1], heavy) && near(amps[2], heavy), "each of two parallel tracks between a source and a sink is asked for the whole current");
    const std::vector<BranchNode> spurred{source(heavy), wire(), wire(), sink(heavy), wire(), idle()};
    const std::vector<double> spur = branch_amps(spurred, {{1, 2}, {3, 4}, {3}, {}, {5}, {}}, BranchCluster::finished);
    require(near(spur[1], heavy) && near(spur[2], heavy) && near(spur[4], 0),
            "a parallel track with a dead end hung on it is still asked for the whole current, and the dead end for none");
}

void unbalanced_clusters_keep_the_whole_demand() {
    const std::vector<double> amps = branch_amps({source(heavy), wire(), idle(), wire(), idle()}, {{1}, {2, 3}, {}, {4}, {}}, BranchCluster::finished);
    require(near(amps[1], heavy) && near(amps[3], heavy), "a cluster whose stated currents do not balance asks every track for the whole current");
    const std::vector<double> growing = branch_amps({source(heavy), wire(), sink(light)}, {{1}, {2}, {}}, BranchCluster::growing);
    require(near(growing[1], light), "a tree still being laid is judged by the current its pins exchange so far, since its missing pins come later");
    std::vector<BranchNode> split{source(light), wire()};
    std::vector<std::vector<std::size_t>> touching{{1}, {}};
    for (std::size_t part = 0; part < thirds; ++part) {
        touching[1].push_back(split.size());
        split.push_back(sink(light / static_cast<double>(thirds)));
        touching.push_back({});
    }
    const std::size_t spur = split.size();
    split.push_back(wire());
    split.push_back(idle());
    touching[1].push_back(spur);
    touching.push_back({spur + 1});
    touching.push_back({});
    const std::vector<double> balanced = branch_amps(split, touching, BranchCluster::finished);
    require(near(balanced[spur], 0), "a pin's current divided among its pads still balances, so a dead end from it carries nothing");
    const std::vector<BranchNode> ored{source(heavy), wire(), sink(heavy), wire(), source(heavy), wire(), idle()};
    const std::vector<double> ored_amps = branch_amps(ored, {{1}, {2}, {3, 5}, {4}, {}, {6}, {}}, BranchCluster::finished);
    require(near(ored_amps[1], heavy) && near(ored_amps[3], heavy) && near(ored_amps[5], 0),
            "two OR-ed feeds each supplying the full drawn current charge both feed branches the full current and a zero-current spur nothing");
}

void bad_input_is_refused() {
    bool refused = false;
    try {
        branch_amps({source(heavy), sink(heavy)}, {{}, {}}, BranchCluster::finished);
    } catch (const RouteError&) {
        refused = true;
    }
    require(refused, "a cluster that is not one connected piece is refused");
}

}

int main() {
    try {
        chains_carry_the_whole_current();
        dead_ends_carry_nothing();
        shared_trunks_carry_the_sum();
        plane_vias_take_any_current();
        parallel_tracks_are_each_asked_the_whole();
        unbalanced_clusters_keep_the_whole_demand();
        bad_input_is_refused();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
    std::cout << "route branch contracts: " << checks << " checks passed\n";
    return 0;
}
