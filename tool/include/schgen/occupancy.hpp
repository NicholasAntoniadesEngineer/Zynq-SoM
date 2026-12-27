#pragma once
#include "schgen/execution_accounting.hpp"
#include "schgen/occupancy_precision.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schgen {

struct Halo {
    double w = 0.0;
    double e = 0.0;
    double n = 0.0;
    double s = 0.0;
};

struct Comp {
    double dx = 0.0;
    double dy = 0.0;
    double w = 0.0;
    double h = 0.0;
    int mask = 0;
    // Physical child-face fanout, in the same W/E/N/S frame as this rectangle.
    // Legacy/punch producers retain zero fields and their existing receipts.
    Halo reach{};
    Halo inset{};
};

struct Pose {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

struct NearPoseCandidates {
    std::vector<Pose> poses;
    std::size_t frontier_nodes = 0;
    bool budget_exhausted = false;
    bool search_complete = false;
};

struct CellKey {
    int x = 0;
    int y = 0;
    bool operator==(const CellKey& o) const { return x == o.x && y == o.y; }
};

struct CellKeyHash {
    std::size_t operator()(const CellKey& k) const {
        return (static_cast<std::size_t>(static_cast<uint32_t>(k.x)) << 32)
            ^ static_cast<uint32_t>(k.y);
    }
};

struct Rect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    Halo reach;
    Halo inset;
    int mask = 0;
    int pmask = 0;
    bool main = true;
};

class Occupancy {
public:
    Occupancy(double board_w, double board_h, double clear, double bucket,
              double reach_bound, double step, double frontier_half);

    // Geometry owns no sink. Each operation borrows its invocation's counts;
    // copies, failed trials and refinement never copy or roll back accounting.
    void set_board(double board_w, double board_h);
    void add(double x, double y, double w, double h, const Halo& reach,
             const Halo& inset, int mask, const std::vector<Comp>& comps, QuantizationCounts* counts = nullptr);
    void remove(double x, double y, double w, double h, const Halo& reach,
                const Halo& inset, int mask, const std::vector<Comp>& comps, QuantizationCounts* counts = nullptr);
    bool fits_exhaustive(double x, double y, double w, double h,
                         const Halo& reach, const Halo& inset, int mask,
                         const std::vector<Comp>& comps) const;
    bool fits_hashed(double x, double y, double w, double h,
                     const Halo& reach, const Halo& inset, int mask,
                     const std::vector<Comp>& comps, QuantizationCounts* counts = nullptr) const;
    std::optional<Pose> place_near(double ax, double ay, double w, double h,
                                   const Halo& reach, const Halo& inset,
                                   int mask, const std::vector<Comp>& comps,
                                   double win_x0, double win_x1,
                                   double win_y0, double win_y1, QuantizationCounts* counts = nullptr) const;
    // Ordered legal alternatives for bounded reconsideration. Both limits must
    // be positive. Reaching a limit is not proof that the remaining domain is
    // infeasible. Only fully ordered distance buckets are returned; occupancy
    // is never changed and all executed scalar work remains in counts.
    NearPoseCandidates place_near_candidates(double ax, double ay, double w, double h,
                                   const Halo& reach, const Halo& inset,
                                   int mask, const std::vector<Comp>& comps,
                                   double win_x0, double win_x1, double win_y0, double win_y1,
                                   std::size_t max_poses, std::size_t max_frontier_nodes,
                                   QuantizationCounts* counts = nullptr) const;
    std::size_t rect_count() const { return live_count_; }

private:
    struct BinEntry {
        double bx0 = 0.0;
        double bx1 = 0.0;
        double by0 = 0.0;
        double by1 = 0.0;
        std::uint32_t idx = 0;
        std::uint32_t pad = 0;
    };
    struct FineCell {
        std::vector<BinEntry> top;
        std::vector<BinEntry> bot;
        std::vector<BinEntry> both;
    };
    struct FineGrid {
        std::array<FineCell, 256> bins{};
    };
    void init_splits();
    void detach_fine();
    BinEntry make_bin_entry(const Rect& r, std::uint32_t idx) const;
    void insert_fine_entry(const Rect& r, std::uint32_t idx);
    void erase_fine_entry(const Rect& r, std::uint32_t idx);
    void compact_storage();
    std::optional<Pose> place_near_impl(double ax, double ay, double w, double h,
                                   const Halo& reach, const Halo& inset,
                                   int mask, const std::vector<Comp>& comps,
                                   double win_x0, double win_x1, double win_y0, double win_y1,
                                   QuantizationCounts* counts, NearPoseCandidates* alternatives,
                                   std::size_t max_poses, std::size_t max_frontier_nodes) const;
    std::optional<Pose> place_near_unbounded(
        double w, double h, const Halo& reach, const Halo& inset, int mask,
        const std::vector<Comp>& comps, const Halo& body_h4,
        const std::vector<Halo>& comp_h4,
        const std::vector<std::pair<double, double>>& xs,
        const std::vector<std::pair<double, double>>& ys,
        OccupancyCellCounter cell_count, QuantizationCounts* counts) const;
    std::optional<Pose> place_near_bounded(
        double w, double h, const Halo& reach, const Halo& inset, int mask,
        const std::vector<Comp>& comps, const Halo& body_h4,
        const std::vector<Halo>& comp_h4,
        const std::vector<std::pair<double, double>>& xs,
        const std::vector<std::pair<double, double>>& ys,
        OccupancyCellCounter cell_count, QuantizationCounts* counts,
        NearPoseCandidates* alternatives, std::size_t max_poses,
        std::size_t max_frontier_nodes) const;
    struct Rejection {
        const Rect* obstacle = nullptr;
        const Comp* child = nullptr;
        Halo gaps;
    };
    bool fits_indexed(double x, double y, double w, double h,
                      const Halo& reach, const Halo& inset, int mask,
                      const std::vector<Comp>& comps, const Halo& body_h4,
                      const std::vector<Halo>* comp_h4,
                      OccupancyCellCounter cell_count,
                      Rejection* rejection) const;
    void add_one(double x, double y, double w, double h, const Halo& reach,
                 const Halo& inset, int mask, int pmask, bool main,
                 OccupancyCellCounter cell_count);
    void remove_one(double x, double y, double w, double h, const Halo& reach,
                    const Halo& inset, int mask, int pmask, bool main,
                    OccupancyCellCounter cell_count);
    bool body_clear(double x, double y, double w, double h, const Halo& reach,
                    const Halo& inset, int qmask, int qpmask, bool qmain,
                    bool hashed, QuantizationCounts* counts) const;
    bool query_hashed_cells(double x, double y, double w, double h,
                            const Halo& qh, const Halo& reach,
                            const Halo& inset, int qmask, int qpmask,
                            bool qmain, OccupancyCellCounter cell_count,
                            const Rect** obstacle = nullptr) const;

    double board_w_;
    double board_h_;
    double clear_;
    double bucket_;
    double reach_bound_;
    double step_;
    double frontier_half_;
    std::vector<Rect> rects_;
    std::vector<std::uint8_t> alive_;
    std::size_t live_count_ = 0;
    std::array<double, 16> split_x_{};
    std::array<double, 16> split_y_{};
    std::shared_ptr<FineGrid> fine_;
};

double fanout_sep(const Halo& a_reach, const Halo& a_inset,
                  const Halo& b_reach, const Halo& b_inset, char axis);
Halo halo4(const Halo& reach, const Halo& inset);
bool occ_pair_active(int a_mask, int a_pmask, bool a_main,
                     int b_mask, int b_pmask, bool b_main);
std::pair<double, double> spatial_bounds(double far_ceil, double max_reach,
                                         double clear, double place_clear,
                                         double cable_gap, double need_ceil);
std::pair<double, double> spatial_bounds_accounted(double far_ceil, double max_reach,
    double clear, double place_clear, double cable_gap, double need_ceil,
    QuantizationCounts* counts);
double py_round(double value, int digits);
bool boxes_separated(double ax, double ay, double aw, double ah,
                     double bx, double by, double bw, double bh,
                     double gx, double gy);
bool pairs_hold(const std::vector<std::vector<Rect>>& groups,
                std::size_t subject_count, double clear);

struct PairsBlock {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    Halo reach;
    Halo inset;
    int mask = 0;
    std::vector<Comp> comps;
};

std::vector<Rect> pairs_entity(double x, double y, double w, double h,
                               const Halo& reach, const Halo& inset, int mask,
                               const std::vector<Comp>& comps, QuantizationCounts* counts = nullptr);
std::vector<std::vector<Rect>> pairs_hold_groups(
    const std::vector<PairsBlock>& interior,
    const std::vector<PairsBlock>& edges, double som_x, double som_y,
    double som_w, double som_h, int som_mask,
    const std::vector<Comp>& som_comps, double board_w, double board_h,
    double mh_corner_ko, int punch_mask, QuantizationCounts* counts = nullptr);
bool pairs_hold_from_layout(const std::vector<PairsBlock>& interior,
                            const std::vector<PairsBlock>& edges, double som_x,
                            double som_y, double som_w, double som_h,
                            int som_mask, const std::vector<Comp>& som_comps,
                            double board_w, double board_h,
                            double mh_corner_ko, int punch_mask, double clear, QuantizationCounts* counts = nullptr);

struct EdgeFanoutBlock {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    Halo reach;
    Halo inset;
    char edge = '\0';
};

bool cross_edge_fanout_hold(const std::vector<EdgeFanoutBlock>& blocks,
                            double clear);
bool edge_run_margin_ok(char edge, double x, double y, double w, double h,
                        double board_w, double board_h, double edge_margin,
                        double overflow_tol);
bool edge_runs_margin_ok(
    const std::vector<std::tuple<char, double, double, double, double>>&
        blocks,
    double board_w, double board_h, double edge_margin, double overflow_tol);
std::tuple<double, double, double, double> evict_window(
    double ex, double ey, double ew, double eh, const Halo& e_reach,
    const Halo& e_inset, const std::vector<Comp>& e_comps, double w, double h,
    const Halo& rch, const Halo& ins, const std::vector<Comp>& cc,
    double clear);
bool quads_overlap(const std::vector<std::pair<double, double>>& a,
                   const std::vector<std::pair<double, double>>& b);
std::vector<int> stagger_overlap_ranks(
    const std::vector<std::vector<std::pair<double, double>>>& quads);

}  // namespace schgen
