#include "schgen/route_ampacity.hpp"

#include "schgen/route_board.hpp"

#include <cmath>
#include <string>

namespace schgen::route {

Nm width_for(double amps, Nm copper, bool inner) {
    if (amps <= 0) return 0;
    if (amps > constants::ipc_most_current.value)
        throw RouteError("route: " + std::to_string(amps) + " A is beyond the " + std::to_string(static_cast<int>(constants::ipc_most_current.value)) +
                         " A the IPC-2221 curves cover; such a conductor is a pour over several layers, sized by other means");
    if (copper <= 0) throw RouteError("route: a conductor cannot be sized for its current on a layer whose copper thickness is not stated");
    const double factor = inner ? constants::ipc_inner.value : constants::ipc_outer.value;
    const double area = std::pow(amps / (factor * std::pow(constants::copper_rise.value, constants::ipc_rise_power.value)), 1 / constants::ipc_area_power.value);
    const double thick = static_cast<double>(copper) / constants::mil_length.value;
    return static_cast<Nm>(std::ceil(area / thick * constants::mil_length.value));
}

}
