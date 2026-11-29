#include "schgen/part_checks.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

using namespace schgen;

namespace fixture {
const char* const sheet = "battery";
const char* const ref = "F1";
const char* const lcsc = "C900001";
const char* const real_lcsc = "C187564";
const char* const upstream = "+VBAT_T";
const char* const downstream = "+VFUSED_T";
const char* const key = "battery:F1";
constexpr double i_max = 10.0, v_max = 63.0, continuous = 0.75;
constexpr double cool_celsius = 25.0, warm_celsius = 75.0, cool_fraction = 1.0, warm_fraction = 0.9;
constexpr double mid_fraction = 0.95, rail_volts = 16.8, high_volts = 70.0;
constexpr double safe_amps = 7.0, over_amps = 7.2, hot_ambient = 75.0, outside_ambient = 100.0;
constexpr double real_ambient_fraction = 0.9771, real_safe_amps = 7.3, real_over_amps = 7.4;
constexpr double tolerance = 1e-12, curve_tolerance = 1e-4;
constexpr std::size_t both_checks = 2;
}

std::size_t checks = 0;

void require(bool condition, const std::string& detail) {
    ++checks;
    if (!condition) throw std::runtime_error("fuse rule contract failed: " + detail);
}

bool near(double first, double second, double within) { return std::abs(first - second) <= within; }

PartRatings fuse_row() {
    PartRatings row;
    row.kind = part_rating_fuse_kind;
    row.i_max = fixture::i_max;
    row.v_max = fixture::v_max;
    row.continuous = fixture::continuous;
    row.rerate = {{fixture::cool_celsius, fixture::cool_fraction}, {fixture::warm_celsius, fixture::warm_fraction}};
    row.source = "fixture fuse";
    return row;
}

PartRatingsTable table_of(const PartRatings& row, const std::string& lcsc = fixture::lcsc) { return {{lcsc, row}}; }

ProjectCircuit fused_sheet(const std::string& lcsc = fixture::lcsc) {
    ProjectCircuit sheet;
    sheet.name = fixture::sheet;
    sheet.circuit.name = fixture::sheet;
    CircuitPartIr part;
    part.ref = fixture::ref;
    part.value = "10A";
    part.lib_id = "0458010.DR:0458010.DR";
    part.fields = {{"LCSC", lcsc}};
    sheet.circuit.parts = {part};
    CircuitNetIr in, out;
    in.name = fixture::upstream;
    in.net_class = "power";
    in.pins = {{fixture::ref, "1"}};
    out.name = fixture::downstream;
    out.net_class = "power";
    out.pins = {{fixture::ref, "2"}};
    sheet.circuit.nets = {in, out};
    return sheet;
}

PowerPolicy policy_at(double volts) {
    PowerPolicy policy = default_power_policy();
    policy.rails = {{fixture::upstream, {volts, "fixture", std::nullopt}}, {fixture::downstream, {volts, "fixture", std::nullopt}}};
    return policy;
}

PowerCheckResult power_carrying(double amps) {
    PowerCheckResult power;
    power.bridges = {{fixture::sheet, fixture::ref, fixture::upstream, fixture::downstream}};
    power.rails = {{fixture::upstream, amps}, {fixture::downstream, amps}};
    return power;
}

const PartCheckRecord& record_of(const PartCheckResult& result, const std::string& rule) {
    for (const PartCheckRecord& record : result.evaluated)
        if (record.rule == rule) return record;
    throw std::runtime_error("fuse rule contract failed: no record for " + rule);
}

bool finding_starts(const PartCheckResult& result, const std::string& head) {
    return result.findings.size() == 1 && result.findings.front().rfind(head, 0) == 0;
}

void curve_is_interpolated() {
    const PartRatings row = fuse_row();
    const auto middle = fuse_rerate_at(row.rerate, thermal_ambient_c);
    require(middle && near(*middle, fixture::mid_fraction, fixture::tolerance), "the curve is read linearly between its points");
    require(fuse_rerate_at(row.rerate, fixture::cool_celsius) == fixture::cool_fraction, "a stated point is returned exactly");
    require(fuse_rerate_at(row.rerate, fixture::warm_celsius) == fixture::warm_fraction, "the last point is returned exactly");
    require(!fuse_rerate_at(row.rerate, fixture::outside_ambient), "the curve is never extrapolated above its span");
    require(!fuse_rerate_at(row.rerate, -fixture::outside_ambient), "the curve is never extrapolated below its span");
    require(!fuse_rerate_at({}, thermal_ambient_c), "an empty curve gives nothing");
    require(!fuse_rerate_at({{fixture::warm_celsius, fixture::warm_fraction}, {fixture::cool_celsius, fixture::cool_fraction}}, thermal_ambient_c),
            "a curve whose temperatures fall gives nothing");
}

void transport_keeps_fuse_data() {
    const PartRatings row = fuse_row();
    const auto back = part_ratings_from_json(part_ratings_json(row));
    require(back && back->kind == row.kind && back->continuous == row.continuous && back->rerate.size() == row.rerate.size(),
            "a fuse row survives the ratings transport with its fuse keys");
    require(back->rerate.front().celsius == fixture::cool_celsius && back->rerate.back().fraction == fixture::warm_fraction, "the transported curve keeps its points");
    PartRatings plain;
    plain.kind = "res";
    JsonNode stray = part_ratings_json(plain);
    stray.object_value.emplace_back("continuous", parse_json_text("0.75", "fixture"));
    bool refused = false;
    try {
        part_ratings_from_json(stray);
    } catch (const std::runtime_error& error) {
        refused = std::string(error.what()).find("fuse row only") != std::string::npos;
    }
    require(refused, "the ratings transport refuses fuse keys on a row that is not a fuse");
}

void rule_passes() {
    const PartCheckResult result = analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(fuse_row()));
    require(result.ok() && result.findings.empty() && result.unspecced.empty(), "a fuse inside both ratings passes");
    require(result.checked == fixture::both_checks && result.evaluated.size() == fixture::both_checks, "a fuse is checked for current and for voltage");
    const PartCheckRecord& current = record_of(result, "FUSE_CURRENT");
    require(current.verdict == PartCheckVerdict::pass && current.bound == PartCheckBound::at_most && current.quantity == part_check_current_quantity,
            "the current check is an upper bound on current");
    require(current.stress == fixture::safe_amps && current.rating == fixture::i_max && current.ratio == fixture::safe_amps / fixture::i_max,
            "the current check carries the downstream rail total against i_max");
    require(current.limit && near(*current.limit, fixture::continuous * fixture::mid_fraction, fixture::tolerance),
            "the allowed fraction is continuous times the re-rating at the design ambient");
    const PartCheckRecord& voltage = record_of(result, "FUSE_VOLTAGE");
    require(voltage.verdict == PartCheckVerdict::pass && voltage.bound == PartCheckBound::at_least && voltage.quantity == part_check_voltage_quantity,
            "the voltage check is a lower bound on the rating");
    require(voltage.stress == fixture::rail_volts && voltage.rating == fixture::v_max && voltage.ratio == fixture::v_max / fixture::rail_volts,
            "the voltage check carries the highest pin rail against v_max");
    const std::string report = part_rules_report(result);
    require(report.find("enforced: FUSE_CURRENT") != std::string::npos && report.find("FUSE_VOLTAGE") != std::string::npos,
            "the report header names the fuse rules");
    require(report.find("PART RULES: PASS") != std::string::npos, "the report passes");
}

void over_current_fails() {
    const PartCheckResult result = analyze_part_rules({fused_sheet()}, power_carrying(fixture::over_amps), policy_at(fixture::rail_volts), table_of(fuse_row()));
    require(!result.ok() && finding_starts(result, std::string("FUSE_CURRENT ") + fixture::key), "a fuse carrying more than its allowance fails");
    require(record_of(result, "FUSE_CURRENT").verdict == PartCheckVerdict::fail, "the failing current check is recorded as a failure");
    require(record_of(result, "FUSE_VOLTAGE").verdict == PartCheckVerdict::pass, "the voltage check stands on its own");
    PartRulePolicy hot;
    hot.ambient_c = fixture::hot_ambient;
    const PartCheckResult warm = analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(fuse_row()), hot);
    require(finding_starts(warm, "FUSE_CURRENT"), "the design ambient in the policy moves the allowance");
    ProjectCircuit waived = fused_sheet();
    waived.circuit.waivers = {{"part_rule_waivers", fixture::ref, "fixture reason"}};
    const PartCheckResult kept = analyze_part_rules({waived}, power_carrying(fixture::over_amps), policy_at(fixture::rail_volts), table_of(fuse_row()));
    require(kept.ok() && kept.waived.size() == 1 && record_of(kept, "FUSE_CURRENT").verdict == PartCheckVerdict::waived, "an author waiver covers an over-current fuse");
    require(kept.notes.size() == 1 && kept.notes.front().find("WAIVED FUSE_CURRENT") != std::string::npos, "the waived finding is reported as a note");
}

void over_voltage_fails() {
    const PartCheckResult result = analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::high_volts), table_of(fuse_row()));
    require(!result.ok() && finding_starts(result, std::string("FUSE_VOLTAGE ") + fixture::key), "a fuse on a rail above its rating fails");
    const PartCheckRecord& voltage = record_of(result, "FUSE_VOLTAGE");
    require(voltage.verdict == PartCheckVerdict::fail && voltage.stress == fixture::high_volts, "the failing voltage check is recorded with its rail");
}

void missing_data_is_an_error() {
    const auto error_of = [](const PartCheckResult& result, const std::string& rule, const std::string& words) {
        const PartCheckRecord& record = record_of(result, rule);
        return !result.ok() && record.verdict == PartCheckVerdict::fail && record.bound == PartCheckBound::none &&
               result.findings.size() == 1 && result.findings.front().find(words) != std::string::npos && result.checked == result.evaluated.size();
    };
    PartRatings no_continuous = fuse_row();
    no_continuous.continuous.reset();
    const auto bare = analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(no_continuous));
    require(error_of(bare, "FUSE_CURRENT", "lacks continuous"), "a fuse row without continuous is an error");
    PartRatings no_curve = fuse_row();
    no_curve.rerate.clear();
    require(error_of(analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(no_curve)), "FUSE_CURRENT", "lacks rerate"),
            "a fuse row without rerate is an error");
    PowerCheckResult unbridged = power_carrying(fixture::safe_amps);
    unbridged.bridges.clear();
    require(error_of(analyze_part_rules({fused_sheet()}, unbridged, policy_at(fixture::rail_volts), table_of(fuse_row())), "FUSE_CURRENT", "no bridge"),
            "a fuse with no bridge is an error");
    PowerCheckResult untotalled = power_carrying(fixture::safe_amps);
    untotalled.rails.pop_back();
    require(error_of(analyze_part_rules({fused_sheet()}, untotalled, policy_at(fixture::rail_volts), table_of(fuse_row())), "FUSE_CURRENT", fixture::downstream),
            "a fuse whose downstream rail has no total is an error");
    PartRulePolicy outside;
    outside.ambient_c = fixture::outside_ambient;
    require(error_of(analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(fuse_row()), outside), "FUSE_CURRENT", "no fraction"),
            "a design ambient beyond the curve is an error");
    PowerPolicy unresolved = default_power_policy();
    unresolved.rails.clear();
    require(error_of(analyze_part_rules({fused_sheet()}, power_carrying(fixture::safe_amps), unresolved, table_of(fuse_row())), "FUSE_VOLTAGE", "no rail voltage"),
            "a fuse whose pins resolve no rail voltage is an error");
    ProjectCircuit waived = fused_sheet();
    waived.circuit.waivers = {{"part_rule_waivers", fixture::ref, "fixture reason"}};
    require(error_of(analyze_part_rules({waived}, power_carrying(fixture::safe_amps), policy_at(fixture::rail_volts), table_of(no_continuous)), "FUSE_CURRENT", "lacks continuous"),
            "a waiver never covers missing fuse data");
}

void real_fuse_row() {
    const PartRatingsTable& table = default_part_ratings();
    const PartRatings* row = nullptr;
    for (const auto& [code, rating] : table)
        if (code == fixture::real_lcsc) row = &rating;
    require(row && row->kind == part_rating_fuse_kind && row->i_max == fixture::i_max && row->v_max == fixture::v_max && row->continuous == fixture::continuous,
            "the 0458010.DR row is a 10 A, 63 V fuse with the 25 % continuous derating");
    const auto fraction = fuse_rerate_at(row->rerate, thermal_ambient_c);
    require(fraction && near(*fraction, fixture::real_ambient_fraction, fixture::curve_tolerance), "the Littelfuse 458 curve gives its fraction at the design ambient");
    const auto run = [&](double amps) {
        return analyze_part_rules({fused_sheet(fixture::real_lcsc)}, power_carrying(amps), policy_at(fixture::rail_volts), table);
    };
    require(run(fixture::real_safe_amps).ok(), "the real fuse passes just under its allowance at the design ambient");
    require(finding_starts(run(fixture::real_over_amps), "FUSE_CURRENT"), "the real fuse fails just over its allowance at the design ambient");
}

}

int main() {
    try {
        curve_is_interpolated();
        transport_keeps_fuse_data();
        rule_passes();
        over_current_fails();
        over_voltage_fails();
        missing_data_is_an_error();
        real_fuse_row();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
    std::cout << "fuse rule contracts: " << checks << " checks passed\n";
    return 0;
}
