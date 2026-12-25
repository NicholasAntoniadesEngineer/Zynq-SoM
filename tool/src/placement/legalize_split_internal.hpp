#pragma once

#include "schgen/legalize.hpp"
#include "schgen/legalize_precision.hpp"
#include "schgen/occupancy.hpp"
#include "accurate_norm.hpp"
#include "schgen/quantize.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schgen::legalize_detail {

std::string pair_key(const std::string& a, const std::string& b);

void collect_nodes(const std::vector<NamedEdge>& edges,
                   const std::vector<std::string>& names,
                   std::vector<std::string>* nodes,
                   std::unordered_map<std::string, int>* index);

void edges_to_arrays(const std::vector<NamedEdge>& edges,
                     const std::unordered_map<std::string, int>& index,
                     std::vector<int>* src, std::vector<int>* dst,
                     std::vector<double>* cost);

}
