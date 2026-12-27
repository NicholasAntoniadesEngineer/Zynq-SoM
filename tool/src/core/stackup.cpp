#include "schgen/stackup.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/run_config.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

namespace schgen {
namespace {

const int rear_ordinal = 31;

constexpr NamedConstant ipc_stripline_z0_coeff{
    "ipc_stripline_z0_coeff", 60.0, "ohm", "physical",
    "IPC-2141 / Wadell stripline characteristic impedance leading coefficient"};
constexpr NamedConstant ipc_stripline_b_mult{
    "ipc_stripline_b_mult", 4.0, "ratio", "physical",
    "IPC-2141 / Wadell stripline dielectric thickness multiplier inside logarithm numerator"};
constexpr NamedConstant ipc_stripline_denom_coeff{
    "ipc_stripline_denom_coeff", 0.67, "ratio", "physical",
    "IPC-2141 / Wadell stripline denominator empirical factor"};
constexpr NamedConstant ipc_stripline_width_coeff{
    "ipc_stripline_width_coeff", 0.8, "ratio", "physical",
    "IPC-2141 / Wadell stripline effective trace width multiplier"};
constexpr NamedConstant cohn_coupling_coeff{
    "cohn_coupling_coeff", 0.347, "ratio", "physical",
    "Cohn / Wadell edge-coupled stripline odd-mode differential coupling coefficient"};
constexpr NamedConstant cohn_coupling_exp{
    "cohn_coupling_exp", 2.9, "ratio", "physical",
    "Cohn / Wadell edge-coupled stripline gap-to-dielectric decay exponent"};
constexpr NamedConstant stripline_impedance_tolerance{
    "stripline_impedance_tolerance", 0.10, "ratio", "policy",
    "JLCPCB 10% controlled-impedance matching tolerance for inner stripline pair layers"};
[[maybe_unused]] constexpr std::array stackup_local_registry{
    ipc_stripline_z0_coeff, ipc_stripline_b_mult, ipc_stripline_denom_coeff,
    ipc_stripline_width_coeff, cohn_coupling_coeff, cohn_coupling_exp,
    stripline_impedance_tolerance};

std::optional<Stackup>& selection() {
    static std::optional<Stackup> chosen;
    return chosen;
}

[[noreturn]] void fail(const std::string& where, const std::string& what) {
    throw std::runtime_error("stack-up " + where + ": " + what);
}

const JsonNode& member(const JsonNode& node, const std::string& key, JsonKind kind, const std::string& where) {
    const JsonNode* found = object_field(node, key);
    if (!found || found->kind != kind) fail(where, "field '" + key + "' is missing or has the wrong type");
    return *found;
}

double positive(const JsonNode& node, const std::string& key, const std::string& where) {
    const double value = member(node, key, JsonKind::Number, where).number_value;
    if (!(value > 0)) fail(where, "field '" + key + "' must be positive");
    return value;
}

CopperRole role_of(char letter, const std::string& where) {
    switch (letter) {
    case 'S': return CopperRole::signal;
    case 'G': return CopperRole::ground;
    case 'P': return CopperRole::power;
    }
    fail(where, std::string("role letter '") + letter + "' is not S, G or P");
}

const char* role_label(CopperRole role) {
    switch (role) {
    case CopperRole::signal: return "Sig";
    case CopperRole::ground: return "GND";
    case CopperRole::power: return "PWR";
    }
    throw std::logic_error("unknown copper role");
}

std::string trimmed(double value) {
    std::ostringstream text;
    text << value;
    return text.str();
}

int parse_impedance_key(const std::string& key, const std::string& where) {
    std::size_t used = 0;
    int value = 0;
    try {
        value = std::stoi(key, &used);
    } catch (const std::exception&) {
        fail(where, "single_ended key '" + key + "' must be a positive integer impedance");
    }
    if (used != key.size() || value <= 0)
        fail(where, "single_ended key '" + key + "' must be a positive integer impedance");
    return value;
}

std::string build_copper_layers(Stackup& stackup, const std::string& roles, double outer, double inner,
                                const std::string& where) {
    std::string order;
    for (std::size_t index = 0; index < roles.size(); ++index) {
        const bool first = index == 0, last = index + 1 == roles.size();
        CopperLayer layer;
        layer.ordinal = last ? rear_ordinal : static_cast<int>(index);
        layer.name = first ? "F.Cu" : last ? "B.Cu" : "In" + std::to_string(index) + ".Cu";
        layer.role = role_of(roles[index], where);
        layer.thickness_mm = first || last ? outer : inner;
        layer.label = "L" + std::to_string(index + 1) + " (" + role_label(layer.role) + ")";
        order += std::string(index ? " / " : "") + role_label(layer.role);
        stackup.copper.push_back(std::move(layer));
    }
    if (stackup.copper.front().role != CopperRole::signal || stackup.copper.back().role != CopperRole::signal)
        fail(where, "both outer layers carry parts and must be signal layers");
    return order;
}

void parse_dielectrics(Stackup& stackup, const std::vector<JsonNode>& between, const std::string& where) {
    for (std::size_t gap = 0; gap < between.size(); ++gap) {
        if (between[gap].kind != JsonKind::Array || between[gap].array_value.empty())
            fail(where, "the dielectric under copper layer " + std::to_string(gap + 1) + " is empty");
        for (const JsonNode& sheet : between[gap].array_value) {
            DielectricLayer layer;
            layer.name = "dielectric " + std::to_string(stackup.dielectric.size() + 1);
            layer.kind = require_string(sheet, "kind", false, where);
            layer.material = require_string(sheet, "material", false, where);
            layer.thickness_mm = positive(sheet, "thickness_mm", where);
            layer.permittivity = positive(sheet, "permittivity", where);
            layer.above = gap;
            stackup.dielectric.push_back(std::move(layer));
        }
    }
}

void parse_pair_overrides(DifferentialGeometry& pair, const JsonNode& overrides, const std::string& where) {
    if (overrides.kind == JsonKind::Object) {
        for (const auto& [layer_name, entry] : overrides.object_value) {
            if (entry.kind != JsonKind::Object) fail(where, "layer_overrides entry for '" + layer_name + "' must be an object");
            reject_unknown_keys(entry, {"width_mm", "gap_mm"}, where + " layer_overrides." + layer_name);
            pair.layer_overrides.push_back({layer_name, positive(entry, "width_mm", where), positive(entry, "gap_mm", where)});
        }
    } else if (overrides.kind == JsonKind::Array) {
        for (const JsonNode& entry : overrides.array_value) {
            if (entry.kind != JsonKind::Object) fail(where, "layer_overrides array entries must be objects");
            reject_unknown_keys(entry, {"layer", "width_mm", "gap_mm"}, where + " layer_overrides");
            pair.layer_overrides.push_back({require_string(entry, "layer", false, where),
                                            positive(entry, "width_mm", where), positive(entry, "gap_mm", where)});
        }
    } else {
        fail(where, "field 'layer_overrides' must be an object or array");
    }
}

void parse_pairs(Stackup& stackup, const JsonNode& node, const std::string& where) {
    for (const JsonNode& row : member(node, "pairs", JsonKind::Array, where).array_value) {
        reject_unknown_keys(row, {"impedance", "width_mm", "gap_mm", "source", "inner_width_mm", "inner_gap_mm",
                                  "layer_overrides"}, "stack-up " + where + " pair");
        DifferentialGeometry pair;
        pair.impedance = static_cast<int>(positive(row, "impedance", where));
        pair.width_mm = positive(row, "width_mm", where);
        pair.gap_mm = positive(row, "gap_mm", where);
        pair.source = require_string(row, "source", false, where);
        const JsonNode* inner_w = object_field(row, "inner_width_mm");
        const JsonNode* inner_g = object_field(row, "inner_gap_mm");
        if (inner_w || inner_g) {
            if (!inner_w || !inner_g) fail(where, "pair inner_width_mm and inner_gap_mm must both be set");
            pair.inner_width_mm = positive(row, "inner_width_mm", where);
            pair.inner_gap_mm = positive(row, "inner_gap_mm", where);
        }
        if (const JsonNode* overrides = object_field(row, "layer_overrides"))
            parse_pair_overrides(pair, *overrides, where);
        if (stackup.pair(pair.impedance)) fail(where, "impedance " + std::to_string(pair.impedance) + " is listed twice");
        stackup.pairs.push_back(std::move(pair));
    }
}

void parse_single_ended(Stackup& stackup, const JsonNode& node, const std::string& where) {
    const JsonNode* se = object_field(node, "single_ended");
    if (!se) return;
    if (se->kind == JsonKind::Object) {
        for (const auto& [key, entry] : se->object_value) {
            if (entry.kind != JsonKind::Object) fail(where, "single_ended entry '" + key + "' must be an object");
            reject_unknown_keys(entry, {"outer_width_mm", "inner_width_mm", "source"}, where + " single_ended." + key);
            SingleEndedGeometry row;
            row.impedance = parse_impedance_key(key, where);
            row.outer_width_mm = positive(entry, "outer_width_mm", where);
            row.inner_width_mm = positive(entry, "inner_width_mm", where);
            if (object_field(entry, "source")) row.source = require_string(entry, "source", true, where);
            if (stackup.single_ended_impedance(row.impedance))
                fail(where, "single_ended impedance " + std::to_string(row.impedance) + " is listed twice");
            stackup.single_ended.push_back(std::move(row));
        }
    } else if (se->kind == JsonKind::Array) {
        for (const JsonNode& entry : se->array_value) {
            if (entry.kind != JsonKind::Object) fail(where, "single_ended array entries must be objects");
            reject_unknown_keys(entry, {"impedance", "outer_width_mm", "inner_width_mm", "source"}, where + " single_ended");
            SingleEndedGeometry row;
            row.impedance = static_cast<int>(positive(entry, "impedance", where));
            row.outer_width_mm = positive(entry, "outer_width_mm", where);
            row.inner_width_mm = positive(entry, "inner_width_mm", where);
            if (object_field(entry, "source")) row.source = require_string(entry, "source", true, where);
            if (stackup.single_ended_impedance(row.impedance))
                fail(where, "single_ended impedance " + std::to_string(row.impedance) + " is listed twice");
            stackup.single_ended.push_back(std::move(row));
        }
    } else {
        fail(where, "field 'single_ended' must be an object or array");
    }
}

Stackup parse_stackup(const JsonNode& node) {
    Stackup stackup;
    stackup.fabricator_name = require_string(node, "name", false, "stack-up");
    const std::string& where = stackup.fabricator_name;
    reject_unknown_keys(node, {"name", "fabricator", "thickness_mm", "outer_copper_mm", "inner_copper_mm", "outer_oz", "inner_oz", "roles",
                               "between", "pair_basis", "pairs", "single_ended"}, "stack-up " + where);
    stackup.fabricator = require_string(node, "fabricator", false, where);
    stackup.thickness_mm = positive(node, "thickness_mm", where);
    const double outer = positive(node, "outer_copper_mm", where), inner = positive(node, "inner_copper_mm", where);
    stackup.outer_oz = positive(node, "outer_oz", where);
    stackup.inner_oz = positive(node, "inner_oz", where);
    const std::string roles = require_string(node, "roles", false, where);
    if (roles.size() < 2) fail(where, "a board needs two copper layers");
    const auto& between = member(node, "between", JsonKind::Array, where).array_value;
    if (between.size() + 1 != roles.size()) fail(where, "every neighbouring copper pair needs its dielectric");
    const std::string order = build_copper_layers(stackup, roles, outer, inner, where);
    parse_dielectrics(stackup, between, where);
    stackup.pair_basis = require_string(node, "pair_basis", true, where);
    parse_pairs(stackup, node, where);
    parse_single_ended(stackup, node, where);
    if (!stackup.pairs.empty() && stackup.pair_basis.empty()) fail(where, "pair widths need a stated basis");
    const std::string count = std::to_string(roles.size());
    stackup.summary = count + "-layer " + trimmed(stackup.thickness_mm) + " mm (" + order + ")";
    stackup.brief = count + "L " + trimmed(stackup.thickness_mm) + "mm";
    const DielectricLayer& top = stackup.dielectric.front();
    stackup.prepreg = top.material + " prepreg " + trimmed(top.thickness_mm) + "mm";
    return stackup;
}

struct GroundBounds {
    std::size_t above = 0;
    std::size_t below = 0;
};

struct DielectricSpan {
    double thickness_mm = 0.0;
    double permittivity = 0.0;
};

std::optional<GroundBounds> find_ground_bounds(const Stackup& stackup, std::size_t index) {
    if (index == 0 || index >= stackup.copper.size() || index + 1 >= stackup.copper.size() ||
        stackup.copper[index].role != CopperRole::signal)
        return std::nullopt;
    std::size_t above = index - 1;
    while (above > 0 && stackup.copper[above].role == CopperRole::signal) --above;
    if (stackup.copper[above].role != CopperRole::ground) return std::nullopt;
    std::size_t below = index + 1;
    while (below + 1 < stackup.copper.size() && stackup.copper[below].role == CopperRole::signal) ++below;
    if (stackup.copper[below].role != CopperRole::ground) return std::nullopt;
    return GroundBounds{above, below};
}

double gap_permittivity(const Stackup& stackup, std::size_t gap) {
    double thickness = 0.0;
    double weighted = 0.0;
    for (const DielectricLayer& layer : stackup.dielectric) {
        if (layer.above != gap) continue;
        thickness += layer.thickness_mm;
        weighted += layer.thickness_mm * layer.permittivity;
    }
    return thickness > 0.0 ? weighted / thickness : 0.0;
}

DielectricSpan dielectric_span(const Stackup& stackup, std::size_t from, std::size_t to) {
    double thickness = 0.0;
    double weighted = 0.0;
    for (const DielectricLayer& layer : stackup.dielectric) {
        if (layer.above < from || layer.above >= to) continue;
        thickness += layer.thickness_mm;
        weighted += layer.thickness_mm * layer.permittivity;
    }
    for (std::size_t intermediate = from + 1; intermediate < to; ++intermediate) {
        const double er_above = gap_permittivity(stackup, intermediate - 1);
        const double er_below = gap_permittivity(stackup, intermediate);
        double er_local = 0.0;
        if (er_above > 0.0 && er_below > 0.0) {
            er_local = (er_above + er_below) / 2.0;
        } else {
            er_local = er_above > 0.0 ? er_above : er_below;
        }
        if (!(er_local > 0.0)) return {};
        thickness += stackup.copper[intermediate].thickness_mm;
        weighted += stackup.copper[intermediate].thickness_mm * er_local;
    }
    if (!(thickness > 0.0) || !(weighted > 0.0)) return {};
    return {thickness, weighted / thickness};
}

std::optional<double> ipc_stripline_z0(double height_mm, double er, double width_mm, double thickness_mm) {
    const double pi = std::acos(-1.0);
    const double b = 2.0 * height_mm + thickness_mm;
    const double arg = (ipc_stripline_b_mult.value * b) /
                       (ipc_stripline_denom_coeff.value * pi * (ipc_stripline_width_coeff.value * width_mm + thickness_mm));
    if (!(arg > 1.0)) return std::nullopt;
    return (ipc_stripline_z0_coeff.value / std::sqrt(er)) * std::log(arg);
}

}

const CopperLayer& Stackup::reference_of(bool rear) const { return rear ? copper[copper.size() - 2] : copper[1]; }

std::vector<std::string> Stackup::ground_layers() const {
    std::vector<std::string> names;
    for (const CopperLayer& layer : copper)
        if (layer.role == CopperRole::ground) names.push_back(layer.name);
    return names;
}

std::size_t Stackup::signal_layers() const {
    return static_cast<std::size_t>(std::count_if(copper.begin(), copper.end(), [](const CopperLayer& layer) {
        return layer.role == CopperRole::signal;
    }));
}

bool Stackup::ground_referenced(bool rear) const { return reference_of(rear).role == CopperRole::ground; }

bool Stackup::ground_bounded_inner(std::size_t index) const { return find_ground_bounds(*this, index).has_value(); }

std::optional<double> Stackup::stripline_diff_impedance(std::size_t index, double width_mm, double gap_mm) const {
    if (!(width_mm > 0.0) || !(gap_mm > 0.0)) return std::nullopt;
    const auto bounds = find_ground_bounds(*this, index);
    if (!bounds) return std::nullopt;
    const DielectricSpan span1 = dielectric_span(*this, bounds->above, index);
    const DielectricSpan span2 = dielectric_span(*this, index, bounds->below);
    const double t = copper[index].thickness_mm;
    if (!(span1.thickness_mm > 0.0) || !(span2.thickness_mm > 0.0) || !(t > 0.0) ||
        !(span1.permittivity > 0.0) || !(span2.permittivity > 0.0))
        return std::nullopt;
    const auto z1 = ipc_stripline_z0(span1.thickness_mm, span1.permittivity, width_mm, t);
    const auto z2 = ipc_stripline_z0(span2.thickness_mm, span2.permittivity, width_mm, t);
    if (!z1 || !z2 || !(*z1 > 0.0) || !(*z2 > 0.0)) return std::nullopt;
    const double z0 = 2.0 * (*z1) * (*z2) / (*z1 + *z2);
    const double h_eff = 2.0 * span1.thickness_mm * span2.thickness_mm / (span1.thickness_mm + span2.thickness_mm);
    const double b_eff = 2.0 * h_eff + t;
    return 2.0 * z0 * (1.0 - cohn_coupling_coeff.value * std::exp(-cohn_coupling_exp.value * gap_mm / b_eff));
}

std::pair<double, double> Stackup::pair_geometry_for_layer(const DifferentialGeometry& geometry,
                                                           const std::string& layer_name) const {
    for (const LayerPairGeometry& entry : geometry.layer_overrides)
        if (entry.layer == layer_name) return {entry.width_mm, entry.gap_mm};
    const bool is_outer = !copper.empty() && (layer_name == copper.front().name || layer_name == copper.back().name);
    if (!is_outer && geometry.inner_width_mm > 0.0 && geometry.inner_gap_mm > 0.0)
        return {geometry.inner_width_mm, geometry.inner_gap_mm};
    return {geometry.width_mm, geometry.gap_mm};
}

std::vector<std::string> Stackup::pair_layers(const DifferentialGeometry& geometry) const {
    if (copper.size() < 2) return {};
    std::vector<std::string> layers;
    if (ground_referenced(false)) layers.push_back(copper.front().name);
    for (std::size_t index = 1; index + 1 < copper.size(); ++index) {
        const auto [width_mm, gap_mm] = pair_geometry_for_layer(geometry, copper[index].name);
        if (const auto z = stripline_diff_impedance(index, width_mm, gap_mm)) {
            if (geometry.impedance > 0 &&
                std::abs(*z - static_cast<double>(geometry.impedance)) <=
                    static_cast<double>(geometry.impedance) * stripline_impedance_tolerance.value)
                layers.push_back(copper[index].name);
        }
    }
    if (ground_referenced(true)) layers.push_back(copper.back().name);
    return layers;
}

const DifferentialGeometry* Stackup::pair(int impedance) const {
    const auto found = std::find_if(pairs.begin(), pairs.end(),
                                    [&](const DifferentialGeometry& row) { return row.impedance == impedance; });
    return found == pairs.end() ? nullptr : &*found;
}

const SingleEndedGeometry* Stackup::single_ended_impedance(int impedance) const {
    const auto found = std::find_if(single_ended.begin(), single_ended.end(),
                                    [&](const SingleEndedGeometry& row) { return row.impedance == impedance; });
    return found == single_ended.end() ? nullptr : &*found;
}

double Stackup::single_ended_width(int impedance, bool inner) const {
    const SingleEndedGeometry* found = single_ended_impedance(impedance);
    if (!found) return 0.0;
    return inner ? found->inner_width_mm : found->outer_width_mm;
}

std::string Stackup::pair_list(const std::string& label, const std::string& unit, const std::string& joint) const {
    std::ostringstream text;
    for (std::size_t index = 0; index < pairs.size(); ++index)
        text << (index ? joint : "") << pairs[index].impedance << label << pairs[index].width_mm << "/"
             << pairs[index].gap_mm << unit;
    return text.str();
}

std::string Stackup::placement_family() const {
    return std::string("top over ") + copper_role_name(reference_of(false).role) + ", rear over " +
           copper_role_name(reference_of(true).role);
}

const char* copper_role_name(CopperRole role) {
    switch (role) {
    case CopperRole::signal: return "signal";
    case CopperRole::ground: return "ground";
    case CopperRole::power: return "power";
    }
    throw std::logic_error("unknown copper role");
}

StackupCatalogue parse_stackups(const JsonNode& document) {
    if (require_string(document, "schema", false, "stack-up catalogue") != "schgen.stackups/1")
        fail("catalogue", "unknown schema");
    reject_unknown_keys(document, {"schema", "source", "stackups"}, "stack-up catalogue");
    require_string(document, "source", false, "stack-up catalogue");
    StackupCatalogue catalogue;
    std::set<std::string> names;
    for (const JsonNode& node : member(document, "stackups", JsonKind::Array, "catalogue").array_value) {
        catalogue.entries.push_back(parse_stackup(node));
        if (!names.insert(catalogue.entries.back().fabricator_name).second)
            fail(catalogue.entries.back().fabricator_name, "listed twice");
    }
    return catalogue;
}

StackupCatalogue load_stackups(const std::filesystem::path& file) {
    return parse_stackups(parse_json_file(file.string()));
}

std::filesystem::path stackup_catalogue_file() { return SCHGEN_STACKUP_CATALOG; }

const Stackup& StackupCatalogue::named(const std::string& name) const {
    const auto found = std::find_if(entries.begin(), entries.end(),
                                    [&](const Stackup& row) { return row.fabricator_name == name; });
    if (found != entries.end()) return *found;
    std::string known;
    for (const Stackup& row : entries) known += (known.empty() ? "" : ", ") + row.fabricator_name;
    fail(name, "is not in the catalogue; known: " + known);
}

void select_stackup(Stackup stackup) { selection() = std::move(stackup); }

const Stackup& board_stackup() {
    if (!selection())
        throw std::runtime_error("no stack-up is selected; a board is built only from an explicit configuration (" +
                                 std::string(run_config_file) + ")");
    return *selection();
}

}
