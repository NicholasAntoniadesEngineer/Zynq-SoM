#pragma once

#include "schgen/thermal_checks.hpp"

#include <cstdint>
#include <filesystem>

namespace schgen {

struct FuseRerate {
    double celsius = 0, fraction = 0;
};
struct PartRatings {
    std::string kind;
    std::optional<double> v_max, i_max, p_max;
    std::optional<std::string> tol, dielectric;
    std::optional<double> temp_max, vin_max, continuous;
    std::vector<FuseRerate> rerate;
    std::string source;
};
using PartRatingsTable = std::vector<std::pair<std::string, PartRatings>>;
const PartRatingsTable& default_part_ratings();
PartRatingsTable parse_part_ratings(const JsonNode&, const std::string& source);
PartRatingsTable load_part_ratings(const std::filesystem::path& file);
std::filesystem::path part_ratings_file();
std::optional<PartRatings> part_ratings_from_json(const JsonNode&);
const PartRatings* ratings_for_part(const CircuitPartIr&, const PartRatingsTable& = default_part_ratings());
std::optional<double> parse_resistor_ohms(const std::string&);
struct PartRulePolicy { double derate_mlcc = 2.0, derate_c0g = 1.5, derate_elec = 1.5, derate_res = 2.0, ambient_c = thermal_ambient_c; };
inline constexpr PartRulePolicy default_part_rule_policy{};
double capacitor_derating(const PartRatings&, const PartRulePolicy& = default_part_rule_policy);
inline constexpr const char* part_rating_fuse_kind = "fuse";
std::optional<double> fuse_rerate_at(const std::vector<FuseRerate>& curve, double celsius);
inline constexpr const char* part_check_voltage_quantity = "voltage";
inline constexpr const char* part_check_power_quantity = "power";
inline constexpr const char* part_check_current_quantity = "current";
enum class PartCheckVerdict : std::uint8_t { pass, fail, waived, advisory };
enum class PartCheckBound : std::uint8_t { none, at_least, at_most };
struct PartCheckRecord {
    std::string sheet, ref, rule, quantity;
    PartCheckVerdict verdict = PartCheckVerdict::pass;
    PartCheckBound bound = PartCheckBound::none;
    std::optional<double> stress, rating, ratio, limit;
};
struct PartCheckResult {
    std::vector<std::string> findings, notes, unspecced;
    ModelWaivers waived;
    std::size_t checked = 0;
    std::vector<PartCheckRecord> evaluated;
    bool ok() const { return findings.empty(); }
};
PartCheckResult analyze_part_rules(const std::vector<ProjectCircuit>& sheets, const PowerCheckResult& power,
    const PowerPolicy& power_policy, const PartRatingsTable& ratings = default_part_ratings(),
    const PartRulePolicy& policy = default_part_rule_policy);
PartCheckResult analyze_part_rules(const std::vector<ProjectCircuit>& sheets, const PowerPolicy& power_policy,
    const PartRatingsTable& ratings = default_part_ratings(), const PartRulePolicy& policy = default_part_rule_policy);
std::string part_rules_report(const PartCheckResult&, const PartRulePolicy& = default_part_rule_policy);
PartCheckResult run_part_checks(const std::vector<ProjectCircuit>& sheets, const std::filesystem::path& reports_dir,
    const PowerPolicy& power_policy, const PowerCheckResult* power = nullptr,
    const PartRatingsTable& ratings = default_part_ratings(), const PartRulePolicy& policy = default_part_rule_policy);
JsonNode part_result_json(const PartCheckResult&);
PartCheckResult part_result_from_json(const JsonNode&);
JsonNode part_ratings_json(const PartRatings&);

}
