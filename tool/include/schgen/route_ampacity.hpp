#pragma once

#include "schgen/named_constant.hpp"
#include "schgen/route_geometry.hpp"

#include <array>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant ipc_outer{"ipc_outer", 0.048, "ratio", "source",
    "factor k for an outer layer in the IPC-2221 formula area[mil2] = (I / (k x rise^b))^(1/c); read 2026-11-28 from the Advanced Circuits trace width calculator, which states the formula and its constants"};
inline constexpr NamedConstant ipc_inner{"ipc_inner", 0.024, "ratio", "source", "factor k for an inner layer in the same IPC-2221 formula; same source, read 2026-11-28"};
inline constexpr NamedConstant ipc_rise_power{"ipc_rise_power", 0.44, "ratio", "source", "exponent b on the temperature rise in the same IPC-2221 formula; same source, read 2026-11-28"};
inline constexpr NamedConstant ipc_area_power{"ipc_area_power", 0.725, "ratio", "source", "exponent c on the conductor area in the same IPC-2221 formula; same source, read 2026-11-28"};
inline constexpr NamedConstant ipc_most_current{"ipc_most_current", 35, "A", "source",
    "largest current the IPC-2221 curves cover; the same source says the formula only extrapolates beyond it, so a larger current is refused"};
inline constexpr NamedConstant mil_length{"mil_length", 25400, "nm", "definition", "one thousandth of an inch, the unit the IPC-2221 formula is stated in"};
inline constexpr NamedConstant copper_rise{"copper_rise", 10, "K", "policy",
    "temperature rise above the board that a conductor is sized for: the lowest rise the IPC-2221 curves cover (10 to 100 K per the same source)"};
struct ViaRating {
    NamedConstant hole, amps;
};
inline constexpr std::array<ViaRating, 5> via_ratings{{
    {{"via_hole_first", 6, "mil", "source", "first hole size of TI SLVA959B table 3-1, via current capacity for a 10 C rise on a 1 oz board per IPC-2152; read 2026-11-28"},
     {"via_amps_first", 0.2, "A", "source", "capacity of a 6 mil via in the same table"}},
    {{"via_hole_second", 8, "mil", "source", "second hole size of the same table"}, {"via_amps_second", 0.55, "A", "source", "capacity of an 8 mil via in the same table"}},
    {{"via_hole_third", 10, "mil", "source", "third hole size of the same table"}, {"via_amps_third", 0.81, "A", "source", "capacity of a 10 mil via in the same table"}},
    {{"via_hole_fourth", 12, "mil", "source", "fourth hole size of the same table"}, {"via_amps_fourth", 0.84, "A", "source", "capacity of a 12 mil via in the same table"}},
    {{"via_hole_fifth", 16, "mil", "source", "fifth hole size of the same table"}, {"via_amps_fifth", 1.1, "A", "source", "capacity of a 16 mil via in the same table"}},
}};
inline constexpr NamedConstant via_hole_metric_min{"via_hole_metric_min", 5.9, "mil", "source",
    "metric 0.15 mm (5.906 mil) standard multilayer finished via hole floor per JLCPCB capabilities and IPC-2152 barrel scaling below the 6 mil TI SLVA959B table entry"};
inline constexpr NamedConstant via_amps_metric_min{"via_amps_metric_min", 0.19, "A", "source",
    "conservative IPC-2152 10 C rise current capacity of a 0.15 mm (5.906 mil) 1 oz plated via barrel scaled from the 6 mil (0.20 A) TI SLVA959B entry"};
inline constexpr std::array route_ampacity_registry{ipc_outer, ipc_inner, ipc_rise_power, ipc_area_power, ipc_most_current, mil_length, copper_rise, via_hole_metric_min, via_amps_metric_min};
}

Nm width_for(double amps, Nm copper, bool inner);
double via_amps(Nm hole);
std::size_t vias_for(double amps, Nm hole);

}
