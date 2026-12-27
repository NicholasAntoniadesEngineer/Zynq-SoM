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

double via_amps(Nm hole) {
    const double mil = static_cast<double>(hole) / constants::mil_length.value;
    const auto& rows = constants::via_ratings;
    if (mil < constants::via_hole_metric_min.value)
        throw RouteError("route: a via hole of " + std::to_string(mil) + " mil is smaller than any the via current table rates; its capacity is not known");
    if (mil < rows.front().hole.value) {
        const double share = (mil - constants::via_hole_metric_min.value) / (rows.front().hole.value - constants::via_hole_metric_min.value);
        return constants::via_amps_metric_min.value + share * (rows.front().amps.value - constants::via_amps_metric_min.value);
    }
    for (std::size_t row = 1; row < rows.size(); ++row)
        if (mil <= rows[row].hole.value) {
            const double share = (mil - rows[row - 1].hole.value) / (rows[row].hole.value - rows[row - 1].hole.value);
            return rows[row - 1].amps.value + share * (rows[row].amps.value - rows[row - 1].amps.value);
        }
    return rows.back().amps.value;
}

std::size_t vias_for(double amps, Nm hole) {
    if (amps <= 0) return 1;
    return static_cast<std::size_t>(std::ceil(amps / via_amps(hole)));
}

}
