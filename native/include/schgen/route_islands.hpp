#pragma once

#include "schgen/route_board.hpp"

#include <cstdint>
#include <vector>

namespace schgen::route {

class Islands {
public:
    Islands() = default;
    Islands(const Board& board, std::size_t layer, const std::vector<const Item*>& drilled);
    std::size_t count() const { return nets_.size(); }
    int net(std::size_t island) const { return nets_[island]; }
    std::size_t cells(std::size_t island) const { return sizes_[island]; }
    Nm least() const { return least_; }
    std::vector<std::size_t> under(const Item& item) const;
    Nm width_between(std::size_t island, const std::vector<const Item*>& from, const std::vector<const Item*>& to, Nm enough, std::vector<Point>* neck = nullptr, const Box* window = nullptr) const;

private:
    Box box_{};
    Nm columns_ = 0, rows_ = 0, least_ = 0;
    std::vector<std::int32_t> label_;
    std::vector<int> nets_;
    std::vector<std::size_t> sizes_;
    std::vector<Box> extents_;
};

}
