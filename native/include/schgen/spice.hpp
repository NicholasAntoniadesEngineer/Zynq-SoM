#pragma once
#include "schgen/power_checks.hpp"
#include "schgen/sheet_roles.hpp"
#include <chrono>

namespace schgen {
struct SpiceLadder {
    double source_volts = 0;
    std::vector<double> upper, lower;
};
struct SpiceCheck {
    std::string name, sheet, kind, detail;
    double value = 0; // Full calculated value; round only for presentation.
    std::string unit;
    std::optional<double> lo, hi;
    std::string engine = "analytic";
    std::optional<double> spice_value;
    std::optional<SpiceLadder> ladder;
    bool ok() const;
};
struct SpiceResult {
    std::vector<SpiceCheck> checks;
    std::vector<std::string> notes;
    std::string engine = "analytic (closed-form linear solutions)";
    // Missing qualification is distinct from an out-of-limit calculation.
    // Preserve completed checks, but never publish aggregate success for it.
    std::vector<std::string> unverified{};
    std::vector<std::string> errors() const;
    // A successful gate needs positive check coverage, not vacuous all_of.
    // Empty coverage is unverified and fails closed for CLI/board consumers.
    bool ok() const;
};
SpiceResult extract_spice_checks(const std::vector<ProjectCircuit>&,
    const PowerPolicy&, const SheetRoles&);
std::optional<std::filesystem::path> ngspice_available();
struct SpiceRunOptions {
    bool allow_ngspice = true;
    // nullopt searches PATH; an explicit executable is never a shell command.
    std::optional<std::filesystem::path> executable;
    std::chrono::milliseconds timeout{30000};
};
void run_ngspice_crosschecks(SpiceResult&, const SpiceRunOptions& = {});
std::string spice_report(const SpiceResult&, bool ngspice_present);
SpiceResult run_spice_checks(const std::vector<ProjectCircuit>&,
    const std::filesystem::path& report_dir, const PowerPolicy&, const SheetRoles&, const SpiceRunOptions& = {});
JsonNode spice_result_json(const SpiceResult&);
}  // namespace schgen
