#include "schgen/json.hpp"
#include "schgen/part_checks.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {

using namespace schgen;

constexpr std::size_t expected_rows = 118;
const char* const expected_first = "C14663";
const char* const expected_last = "C57112";
const char* const inline_name = "inline.json";
const char* const fuse_code = "C187564";
constexpr double fuse_amps = 10, fuse_volts = 63, fuse_continuous = 0.75;
constexpr std::size_t fuse_points = 5;
constexpr double coldest_celsius = -60, coldest_fraction = 1.0875, reference_celsius = 25, reference_fraction = 1.0;
constexpr double hottest_celsius = 125, hottest_fraction = 0.9125;

std::size_t checks = 0;

void require(bool condition, const std::string& detail) {
    ++checks;
    if (!condition) throw std::runtime_error("part ratings contract failed: " + detail);
}

PartRatingsTable parsed(const std::string& text) {
    return parse_part_ratings(parse_json_text(text, inline_name), inline_name);
}

void rejects(const std::string& text, const std::string& needle) {
    bool thrown = false;
    try {
        parsed(text);
    } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        thrown = message.find(needle) != std::string::npos;
        if (!thrown) throw std::runtime_error("expected '" + needle + "', got: " + message);
        require(message.find(inline_name) != std::string::npos, "the message names the file: " + message);
    }
    require(thrown, "accepted: expected '" + needle + "'");
}

std::string document(const std::string& schema, const std::string& rows) {
    return "{\"schema\": \"" + schema + "\", \"ratings\": [" + rows + "]}";
}

std::string with_rows(const std::string& rows) { return document("schgen.part_ratings/1", rows); }

const std::string minimal_row = "{\"lcsc\": \"C1\", \"kind\": \"mlcc\", \"source\": \"fixture\"}";

void real_file_loads() {
    const auto table = load_part_ratings(part_ratings_file());
    require(table.size() == expected_rows, "the real file holds the expected row count");
    require(table.front().first == expected_first, "the first code is the one the table began with");
    require(table.back().first == expected_last, "the last code is the one the table ended with");
    require(default_part_ratings().size() == expected_rows, "default_part_ratings returns the loaded file");
    const auto fuse = std::find_if(table.begin(), table.end(), [](const auto& row) { return row.first == fuse_code; });
    require(fuse != table.end(), "the 0458010.DR fuse has a rating row");
    const PartRatings& row = fuse->second;
    require(row.kind == part_rating_fuse_kind && row.i_max == fuse_amps && row.v_max == fuse_volts && row.continuous == fuse_continuous,
            "the fuse row carries its current, voltage and continuous derating");
    require(row.rerate.size() == fuse_points, "the fuse row carries the five points of its re-rating curve");
    require(row.rerate.front().celsius == coldest_celsius && row.rerate.front().fraction == coldest_fraction, "the curve starts at its coldest point");
    require(row.rerate.back().celsius == hottest_celsius && row.rerate.back().fraction == hottest_fraction, "the curve ends at its hottest point");
    require(fuse_rerate_at(row.rerate, reference_celsius) == reference_fraction, "the curve passes through full rating at 25 C");
    for (const auto& [code, rating] : table)
        require(rating.kind == part_rating_fuse_kind || (!rating.continuous && rating.rerate.empty()), code + " carries fuse keys only if it is a fuse");
}

void shape_is_enforced() {
    rejects(document("schgen.part_ratings/2", minimal_row), "schema must be");
    rejects("{\"ratings\": []}", "schema");
    rejects("{\"schema\": \"schgen.part_ratings/1\"}", "ratings");
    rejects(with_rows(""), "non-empty");
    rejects("{\"schema\": \"schgen.part_ratings/1\", \"ratings\": [], \"extra\": 1}", "unknown key 'extra'");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"mlcc\", \"source\": \"s\", \"colour\": \"red\"}"),
            "unknown key 'colour'");
    rejects(with_rows("{\"kind\": \"mlcc\", \"source\": \"s\"}"), "lcsc");
    rejects(with_rows("{\"lcsc\": \"\", \"kind\": \"mlcc\", \"source\": \"s\"}"), "lcsc");
    rejects(with_rows("{\"lcsc\": \"C1\", \"source\": \"s\"}"), "kind");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"\", \"source\": \"s\"}"), "kind");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"mlcc\"}"), "source");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"mlcc\", \"source\": \"\"}"), "source");
    rejects(with_rows(minimal_row + ", " + minimal_row), "listed twice");
}

void numbers_are_numbers() {
    for (const char* key : {"v_max", "i_max", "p_max", "temp_max", "vin_max", "continuous"}) {
        const std::string head = "{\"lcsc\": \"C1\", \"kind\": \"mlcc\", \"source\": \"s\", \"" + std::string(key) + "\": ";
        rejects(with_rows(head + "\"50\"}"), key);
        rejects(with_rows(head + "null}"), key);
    }
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"mlcc\", \"source\": \"s\", \"tol\": 5}"), "tol");
}

const std::string fuse_head = "{\"lcsc\": \"C2\", \"kind\": \"fuse\", \"source\": \"s\", \"i_max\": 10, \"v_max\": 63";
const std::string fuse_curve = "\"rerate\": [[25, 1.0], [75, 0.95]]";

std::string fuse_with(const std::string& extra) { return with_rows(fuse_head + (extra.empty() ? "" : ", " + extra) + "}"); }

void fuse_rows_are_checked() {
    const auto table = parsed(fuse_with("\"continuous\": 0.75, " + fuse_curve));
    const PartRatings& row = table.front().second;
    require(row.kind == part_rating_fuse_kind && row.continuous == fuse_continuous && row.rerate.size() == 2, "a complete fuse row loads");
    rejects(fuse_with(fuse_curve), "continuous");
    rejects(fuse_with("\"continuous\": 0.75"), "rerate");
    rejects(with_rows("{\"lcsc\": \"C2\", \"kind\": \"fuse\", \"source\": \"s\", \"v_max\": 63, \"continuous\": 0.75, " + fuse_curve + "}"), "i_max");
    rejects(with_rows("{\"lcsc\": \"C2\", \"kind\": \"fuse\", \"source\": \"s\", \"i_max\": 10, \"continuous\": 0.75, " + fuse_curve + "}"), "v_max");
    rejects(with_rows("{\"lcsc\": \"C2\", \"kind\": \"fuse\", \"source\": \"s\", \"i_max\": 0, \"v_max\": 63, \"continuous\": 0.75, " + fuse_curve + "}"), "positive i_max");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"res\", \"source\": \"s\", \"continuous\": 0.75}"), "fuse row only");
    rejects(with_rows("{\"lcsc\": \"C1\", \"kind\": \"res\", \"source\": \"s\", " + fuse_curve + "}"), "fuse row only");
    rejects(fuse_with("\"continuous\": 0, " + fuse_curve), "continuous must be a fraction");
    rejects(fuse_with("\"continuous\": 1.5, " + fuse_curve), "continuous must be a fraction");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": null"), "rerate must be an array");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": \"flat\""), "rerate must be an array");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[25, 1.0]]"), "at least 2");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[25, 1.0, 3], [75, 0.9]]"), "each rerate point");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[25, \"1.0\"], [75, 0.9]]"), "each rerate point");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [25, 75]"), "each rerate point");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[75, 0.9], [25, 1.0]]"), "must rise");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[25, 1.0], [25, 0.9]]"), "must rise");
    rejects(fuse_with("\"continuous\": 0.75, \"rerate\": [[25, 1.0], [75, 0]]"), "above zero");
}

void absent_optionals_stay_absent() {
    const auto table = parsed(with_rows(minimal_row));
    require(table.size() == 1, "one row loaded");
    const PartRatings& row = table.front().second;
    require(!row.v_max && !row.i_max && !row.p_max && !row.temp_max && !row.vin_max, "absent numbers are nullopt");
    require(!row.tol && !row.dielectric, "absent strings are nullopt");
    require(!row.continuous && row.rerate.empty(), "absent fuse keys stay absent");
    require(row.kind == "mlcc" && row.source == "fixture", "required fields are carried");
}

}

int main() {
    try {
        real_file_loads();
        shape_is_enforced();
        numbers_are_numbers();
        fuse_rows_are_checked();
        absent_optionals_stay_absent();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
    std::cout << "part ratings contracts: " << checks << " checks passed\n";
    return 0;
}
