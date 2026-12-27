#pragma once

#include "schgen/floorplan.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/power_checks.hpp"

#include <map>
#include <string>
#include <vector>

namespace schgen {

struct RailPinCurrents {
    std::map<std::string, double> pins;
    std::map<std::string, std::string> taps;
    std::string report;
};

using PinNameMap = std::map<std::string, std::map<std::string, std::string>>;

struct BoardPhysicalPackages;

RailPinCurrents rail_pin_currents(const std::vector<PcbCheckInstance>& parts, const PowerCheckResult& power, const SheetIndex& index, const std::string& ground, const PinNameMap* pin_names = nullptr, const BoardPhysicalPackages* packages = nullptr);

}
