#pragma once

#include "route_run_internal.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"

#include <array>

namespace schgen::route::run_detail {

inline constexpr NamedConstant via_cluster_span_mult{"via_cluster_span_mult", 4, "ratio", "policy",
    "pad-plus-hole-spacing multiplier defining the spatial clustering radius for multi-via gang PourGuard admission in commit"};
[[maybe_unused]] inline constexpr std::array route_run_core_local_registry{via_cluster_span_mult};

}
