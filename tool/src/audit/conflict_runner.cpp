#include "schgen/conflict_suite.hpp"

#include "schgen/atomic_file.hpp"
#include "schgen/json_text.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/layout_stage.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/sexpr.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace schgen {
namespace {

namespace fs = std::filesystem;

constexpr NamedConstant gzip_encode_window_bits{"conflict_gzip_encode_window_bits", 31, "bits", "definition",
    "zlib windowBits 15 plus 16 selecting standard RFC 1952 gzip framing during snapshot compression"};
constexpr NamedConstant gzip_decode_window_bits{"conflict_gzip_decode_window_bits", 47, "bits", "definition",
    "zlib windowBits 15 plus 32 enabling automatic gzip and zlib header detection during decompression"};
constexpr NamedConstant gzip_mem_level{"conflict_gzip_mem_level", 8, "level", "definition",
    "standard zlib internal deflate hash memory level"};
constexpr NamedConstant gzip_chunk_bytes{"conflict_gzip_chunk_bytes", 65536, "bytes", "policy",
    "streaming buffer chunk size for gzip compression and decompression"};
constexpr NamedConstant gzip_compression_level{"conflict_gzip_compression_level", 6, "level", "policy",
    "default deflate compression level balancing speed and compact repository fixtures"};
constexpr NamedConstant missing_mm_tol{"conflict_missing_mm_tol", 0.01, "mm", "policy",
    "floating-point tolerance for power plane missing-copper regression comparisons"};
constexpr NamedConstant area_regress_ratio{"conflict_area_regress_ratio", 1.005, "ratio", "policy",
    "maximum layout board area ratio allowed relative to baseline before flagging a regression"};
constexpr NamedConstant area_improve_eps{"conflict_area_improve_eps", 0.01, "mm2", "policy",
    "minimum layout area reduction in square millimetres counted as an improvement"};
constexpr NamedConstant percent_scale{"conflict_percent_scale", 100.0, "ratio", "definition",
    "percentage scaling factor for displaying layout area deltas"};
constexpr NamedConstant display_precision{"conflict_display_precision", 2, "digits", "policy",
    "decimal digits formatted for timing and floating-point deltas in the scorecard table"};
constexpr NamedConstant table_col_count{"conflict_table_col_count", 6, "columns", "definition",
    "number of columns in the conflict regression ASCII scorecard"};
[[maybe_unused]] constexpr std::array conflict_runner_registry{
    gzip_encode_window_bits, gzip_decode_window_bits, gzip_mem_level, gzip_chunk_bytes,
    gzip_compression_level, missing_mm_tol, area_regress_ratio, area_improve_eps,
    percent_scale, display_precision, table_col_count};

struct CaseManifest {
    std::string id;
    ConflictKind kind = ConflictKind::negotiate;
    std::string tier = "full";
    std::string board;
    std::vector<std::string> target_nets;
    std::vector<std::string> target_pins;
    std::vector<std::string> only_nets;
    std::vector<std::string> power_layers;
    std::string power_class = "POWER";
    std::optional<std::uint64_t> power_seed;
    std::size_t power_seeds = 0;
    std::uint64_t layout_seed = 0;
    bool layout_construct = false;
    bool layout_plan = false;
    bool layout_arrange = false;
    std::size_t route_order = 0;
    std::optional<std::size_t> passes;
    bool expect_pass = true;
};

struct TempDirGuard {
    fs::path path;
    TempDirGuard() {
        std::string templ = (fs::temp_directory_path() / "schgen_conflict_XXXXXX").string();
        if (!::mkdtemp(templ.data())) throw std::runtime_error("conflict-suite: cannot create temp directory");
        path = templ;
    }
    ~TempDirGuard() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;
};

std::string slurp_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("conflict-suite: cannot read " + path.string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::optional<std::string> read_payload(const fs::path& base_path) {
    const fs::path gz_path(base_path.string() + ".gz");
    if (fs::exists(gz_path)) return gzip_decompress(slurp_file(gz_path));
    if (fs::exists(base_path)) return slurp_file(base_path);
    return std::nullopt;
}

std::string require_payload(const fs::path& base_path, const std::string& label) {
    if (auto content = read_payload(base_path)) return *content;
    throw std::runtime_error("conflict-suite: missing required payload " + label + " at " + base_path.string());
}

void write_text_atomic(const fs::path& path, const std::string& content) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    write_atomic_file(path.string(), std::vector<std::uint8_t>(content.begin(), content.end()));
}

void write_gzip_atomic(const fs::path& path, const std::string& content) {
    write_text_atomic(path, gzip_compress(content));
}

std::string first_line(const std::string& text) {
    const std::size_t nl = text.find('\n');
    return nl == std::string::npos ? text : text.substr(0, nl);
}

std::string format_fixed(double value, int prec = static_cast<int>(display_precision.value)) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(prec) << value;
    return oss.str();
}

std::vector<std::string> string_array_field(const JsonNode& obj, const std::string& key) {
    std::vector<std::string> out;
    const JsonNode* field = object_field(obj, key);
    if (!field || field->kind != JsonKind::Array) return out;
    for (const JsonNode& entry : field->array_value) {
        if (entry.kind == JsonKind::String) out.push_back(entry.string_value);
    }
    return out;
}

std::string string_field(const JsonNode& obj, const std::string& key, const std::string& fallback = {}) {
    const JsonNode* field = object_field(obj, key);
    return (field && field->kind == JsonKind::String) ? field->string_value : fallback;
}

bool bool_field(const JsonNode& obj, const std::string& key, bool fallback) {
    const JsonNode* field = object_field(obj, key);
    return (field && field->kind == JsonKind::Bool) ? field->bool_value : fallback;
}

double number_field(const JsonNode& obj, const std::string& key, double fallback) {
    const JsonNode* field = object_field(obj, key);
    return (field && field->kind == JsonKind::Number) ? field->number_value : fallback;
}

std::optional<std::uint64_t> optional_u64_field(const JsonNode& obj, const std::string& key) {
    const JsonNode* field = object_field(obj, key);
    if (!field || field->kind != JsonKind::Number || field->number_value < 0.0) return std::nullopt;
    return static_cast<std::uint64_t>(std::llround(field->number_value));
}

std::string serialize_manifest(const CaseManifest& m) {
    std::vector<json_text::Field> fields;
    fields.emplace_back("id", json_text::text_value(m.id));
    fields.emplace_back("kind", json_text::text_value(conflict_kind_name(m.kind)));
    fields.emplace_back("tier", json_text::text_value(m.tier));
    fields.emplace_back("board", json_text::text_value(m.board));
    fields.emplace_back("target_nets", json_text::names(m.target_nets));
    fields.emplace_back("target_pins", json_text::names(m.target_pins));
    if (!m.only_nets.empty()) fields.emplace_back("only_nets", json_text::names(m.only_nets));
    fields.emplace_back("power_layers", json_text::names(m.power_layers));
    fields.emplace_back("power_class", json_text::text_value(m.power_class));
    if (m.power_seed) fields.emplace_back("power_seed", json_text::integer(static_cast<long long>(*m.power_seed)));
    if (m.power_seeds > 0) fields.emplace_back("power_seeds", json_text::integer(static_cast<long long>(m.power_seeds)));
    fields.emplace_back("layout_seed", json_text::integer(static_cast<long long>(m.layout_seed)));
    if (m.layout_construct) fields.emplace_back("layout_construct", json_text::boolean(true));
    if (m.layout_plan) fields.emplace_back("layout_plan", json_text::boolean(true));
    if (m.layout_arrange) fields.emplace_back("layout_arrange", json_text::boolean(true));
    fields.emplace_back("route_order", json_text::integer(static_cast<long long>(m.route_order)));
    if (m.passes) fields.emplace_back("passes", json_text::integer(static_cast<long long>(*m.passes)));
    fields.emplace_back("expect_pass", json_text::boolean(m.expect_pass));
    return json_text::pretty(json_text::object(fields));
}

CaseManifest parse_manifest(const JsonNode& doc, const std::string& source) {
    CaseManifest m;
    m.id = string_field(doc, "id");
    if (m.id.empty()) throw std::runtime_error(source + ": manifest missing non-empty 'id'");
    const std::string kind_text = string_field(doc, "kind");
    const auto parsed_kind = parse_conflict_kind(kind_text);
    if (!parsed_kind) throw std::runtime_error(source + ": unknown conflict kind '" + kind_text + "'");
    m.kind = *parsed_kind;
    m.tier = string_field(doc, "tier", "full");
    m.board = string_field(doc, "board");
    m.target_nets = string_array_field(doc, "target_nets");
    m.target_pins = string_array_field(doc, "target_pins");
    m.only_nets = string_array_field(doc, "only_nets");
    m.power_layers = string_array_field(doc, "power_layers");
    m.power_class = string_field(doc, "power_class", "POWER");
    m.power_seed = optional_u64_field(doc, "power_seed");
    if (const auto ps = optional_u64_field(doc, "power_seeds")) m.power_seeds = static_cast<std::size_t>(*ps);
    if (const auto ls = optional_u64_field(doc, "layout_seed")) m.layout_seed = *ls;
    m.layout_construct = bool_field(doc, "layout_construct", false);
    m.layout_plan = bool_field(doc, "layout_plan", false);
    m.layout_arrange = bool_field(doc, "layout_arrange", false);
    if (const auto ro = optional_u64_field(doc, "route_order")) m.route_order = static_cast<std::size_t>(*ro);
    if (const auto pa = optional_u64_field(doc, "passes")) m.passes = static_cast<std::size_t>(*pa);
    m.expect_pass = bool_field(doc, "expect_pass", true);
    return m;
}

std::string serialize_metrics(const ConflictMetrics& m) {
    std::vector<json_text::Field> fields{
        {"passed", json_text::boolean(m.passed)},
        {"runtime_s", json_text::number(m.runtime_s)},
        {"coupled", json_text::integer(m.coupled)},
        {"pairs", json_text::integer(m.pairs)},
        {"open", json_text::integer(m.open)},
        {"faults", json_text::integer(m.faults)},
        {"dfm_errors", json_text::integer(m.dfm_errors)},
        {"missing_mm", json_text::number(m.missing_mm)},
        {"area_mm2", json_text::number(m.area_mm2)},
        {"detail", json_text::text_value(m.detail)},
    };
    return json_text::pretty(json_text::object(fields));
}

ConflictMetrics parse_metrics(const JsonNode& doc) {
    ConflictMetrics m;
    m.passed = bool_field(doc, "passed", false);
    m.runtime_s = number_field(doc, "runtime_s", 0.0);
    m.coupled = static_cast<int>(std::llround(number_field(doc, "coupled", 0.0)));
    m.pairs = static_cast<int>(std::llround(number_field(doc, "pairs", 0.0)));
    m.open = static_cast<int>(std::llround(number_field(doc, "open", 0.0)));
    m.faults = static_cast<int>(std::llround(number_field(doc, "faults", 0.0)));
    m.dfm_errors = static_cast<int>(std::llround(number_field(doc, "dfm_errors", 0.0)));
    m.missing_mm = number_field(doc, "missing_mm", 0.0);
    m.area_mm2 = number_field(doc, "area_mm2", 0.0);
    m.detail = string_field(doc, "detail");
    return m;
}

void parse_pair_summary(const std::string& report, int& coupled, int& pairs) {
    const std::string marker = "differential pairs: ";
    const std::size_t pos = report.find(marker);
    if (pos == std::string::npos) return;
    std::istringstream iss(report.substr(pos + marker.size()));
    int c = 0;
    int p = 0;
    std::string of_word;
    if ((iss >> c >> of_word >> p) && of_word == "of") {
        coupled = c;
        pairs = p;
    }
}

PcbDfmPolicy dfm_policy_from_project(const JsonNode& project) {
    PcbDfmPolicy policy;
    const JsonNode* b = object_field(project, "board");
    const JsonNode* ds = b ? object_field(*b, "design_settings") : nullptr;
    const JsonNode* rules = ds ? object_field(*ds, "rules") : nullptr;
    const JsonNode* sc = rules ? object_field(*rules, "min_silk_clearance") : nullptr;
    if (sc && sc->kind == JsonKind::Number && std::isfinite(sc->number_value) && sc->number_value >= 0.0)
        policy.silk_clearance_mm = sc->number_value;
    return policy;
}

std::vector<std::string> detect_power_layers(const std::string& pcb_text, const route::RunSetup& setup) {
    std::vector<std::string> power_layers;
    const Sexpr pcb = sexpr_loads(pcb_text);
    const auto* root = std::get_if<SexprList>(&pcb.v);
    if (!root) return power_layers;
    std::set<std::string> ref_nets(setup.references.begin(), setup.references.end());
    ref_nets.insert("GND");
    std::set<std::string> ref_zone_layers;
    for (const Sexpr& node : *root) {
        const auto* items = std::get_if<SexprList>(&node.v);
        if (!items || items->empty()) continue;
        const auto* tag = std::get_if<Sexpr::Sym>(&items->front().v);
        if (!tag) continue;
        if (tag->name == "layers") {
            for (std::size_t i = 1; i < items->size(); ++i) {
                const auto* entry = std::get_if<SexprList>(&(*items)[i].v);
                if (!entry || entry->size() < 3) continue;
                const auto* lname = std::get_if<std::string>(&(*entry)[1].v);
                const auto* ltype = std::get_if<Sexpr::Sym>(&(*entry)[2].v);
                if (!lname || !ltype) continue;
                const std::string& lkind = ltype->name;
                if (lkind == "power") power_layers.push_back(*lname);
            }
        } else if (tag->name == "zone") {
            std::string net_name;
            std::string layer_name;
            for (const Sexpr& sub : *items) {
                const auto* sl = std::get_if<SexprList>(&sub.v);
                if (!sl || sl->size() < 2) continue;
                const auto* stag = std::get_if<Sexpr::Sym>(&sl->front().v);
                if (!stag) continue;
                if (stag->name == "net_name") {
                    if (const auto* s = std::get_if<std::string>(&(*sl)[1].v)) net_name = *s;
                } else if (stag->name == "layer") {
                    if (const auto* s = std::get_if<std::string>(&(*sl)[1].v)) layer_name = *s;
                }
            }
            if (!layer_name.empty() && ref_nets.count(net_name) != 0) ref_zone_layers.insert(layer_name);
        }
    }
    std::vector<std::string> filtered;
    for (const std::string& l : power_layers) {
        if (ref_zone_layers.count(l) == 0) filtered.push_back(l);
    }
    return filtered;
}

ConflictMetrics run_layout_case(const fs::path& case_dir, const CaseManifest& m) {
    ConflictMetrics metrics;
    const std::string layout_text = require_payload(case_dir / "layout.json", "layout.json");
    const layout::Document doc = layout::read_document(parse_json_text(layout_text, m.id + "/layout.json"));
    const layout::LayFlags flags{m.layout_construct, m.layout_plan, m.layout_arrange};
    layout::SearchChoice choice = layout::search_choice_of(m.layout_seed).first;
    if (!flags.arrange) choice.plan_skip = 0;
    try {
        const layout::LaidProblem laid = layout::lay_problem(doc.problem, doc.placement, flags, choice);
        const double w = layout::to_mm(laid.board.width);
        const double h = layout::to_mm(laid.board.height);
        metrics.passed = true;
        metrics.area_mm2 = w * h;
        metrics.detail = format_fixed(w, 1) + "x" + format_fixed(h, 1) + "mm";
    } catch (const std::exception& err) {
        metrics.passed = false;
        metrics.detail = first_line(err.what());
    }
    return metrics;
}

ConflictMetrics run_power_case(const fs::path& case_dir, const CaseManifest& m) {
    ConflictMetrics metrics;
    const std::string pcb_text = require_payload(case_dir / "board.kicad_pcb", "board.kicad_pcb");
    const std::string pro_text = require_payload(case_dir / "board.kicad_pro", "board.kicad_pro");
    const std::string setup_text = require_payload(case_dir / "route_setup.json", "route_setup.json");
    const JsonNode project = parse_json_text(pro_text, m.id + "/board.kicad_pro");
    const route::RunSetup setup = route::read_setup(parse_json_text(setup_text, m.id + "/route_setup.json"));
    std::vector<std::string> layers = m.power_layers.empty() ? detect_power_layers(pcb_text, setup) : m.power_layers;
    if (layers.empty()) throw std::runtime_error(m.id + ": power case has no power_layers configured or detected");
    route::PourOptions opts;
    if (m.power_seed) opts.single_seed = *m.power_seed;
    const std::size_t seeds = m.power_seeds > 0 ? m.power_seeds
                                                : (m.power_seed ? static_cast<std::size_t>(*m.power_seed + 1) : std::size_t{1});
    const route::RailPours pours = route::pour_rails(pcb_text, project, layers, m.power_class, setup, seeds, 1, opts);
    const bool ready_ok = !pours.ready || pours.ready->ready();
    metrics.passed = pours.ample && ready_ok;
    metrics.missing_mm = layout::to_mm(pours.missing);
    metrics.open = pours.ready ? static_cast<int>(pours.ready->findings()) : 0;
    if (pours.ready) {
        metrics.coupled = static_cast<int>(pours.ready->coupled);
        metrics.pairs = static_cast<int>(pours.ready->pairs);
    }
    metrics.detail = pours.outcome;
    return metrics;
}

ConflictMetrics run_route_case(const fs::path& case_dir, const CaseManifest& m, bool pairs_mode) {
    ConflictMetrics metrics;
    const std::string pcb_text = require_payload(case_dir / "board.kicad_pcb", "board.kicad_pcb");
    const std::string pro_text = require_payload(case_dir / "board.kicad_pro", "board.kicad_pro");
    const std::string setup_text = require_payload(case_dir / "route_setup.json", "route_setup.json");
    const JsonNode project = parse_json_text(pro_text, m.id + "/board.kicad_pro");
    route::RunSetup setup = route::read_setup(parse_json_text(setup_text, m.id + "/route_setup.json"));
    setup.pairs_only = pairs_mode;
    setup.orders = 1;
    setup.order = m.route_order;
    if (!pairs_mode && m.passes && *m.passes > 0) setup.passes = *m.passes;
    if (!m.only_nets.empty()) setup.only.insert(m.only_nets.begin(), m.only_nets.end());
    std::optional<TempDirGuard> ckpt_guard;
    if (auto ckpt_bytes = read_payload(case_dir / "checkpoint.bin")) {
        ckpt_guard.emplace();
        const fs::path ckpt_path = ckpt_guard->path / "checkpoint.bin";
        write_text_atomic(ckpt_path, *ckpt_bytes);
        const auto [stage, ckpt_order] = route::peek_route_checkpoint_header(ckpt_path.string());
        (void)stage;
        setup.checkpoint_in = ckpt_path.string();
        setup.order = static_cast<std::size_t>(ckpt_order);
    }
    const route::RoutedBoard routed = route::route_board(pcb_text, project, setup);
    parse_pair_summary(routed.report, metrics.coupled, metrics.pairs);
    metrics.faults = static_cast<int>(routed.faults);
    if (pairs_mode) {
        metrics.open = std::max(0, metrics.pairs - metrics.coupled);
        metrics.passed = (metrics.faults == 0 && metrics.coupled == metrics.pairs);
        metrics.detail = std::to_string(metrics.coupled) + "/" + std::to_string(metrics.pairs) + " pairs";
    } else {
        metrics.open = static_cast<int>(routed.open);
        metrics.passed = routed.complete;
        metrics.detail = routed.left.empty() ? std::string("complete") : first_line(routed.left);
    }
    return metrics;
}

ConflictMetrics run_dfm_case(const fs::path& case_dir, const CaseManifest& m) {
    ConflictMetrics metrics;
    const std::string pcb_text = require_payload(case_dir / "board.kicad_pcb", "board.kicad_pcb");
    PcbDfmPolicy policy;
    if (auto pro_text = read_payload(case_dir / "board.kicad_pro")) {
        policy = dfm_policy_from_project(parse_json_text(*pro_text, m.id + "/board.kicad_pro"));
    }
    const PcbDfmAuditResult dfm = check_pcb_dfm(sexpr_loads(pcb_text), policy);
    metrics.dfm_errors = static_cast<int>(dfm.errors.size());
    metrics.passed = dfm.ok;
    metrics.detail = dfm.errors.empty() ? std::string("ok") : first_line(dfm.errors.front());
    return metrics;
}

ConflictMetrics execute_case(const fs::path& case_dir, const CaseManifest& m) {
    const auto started = std::chrono::steady_clock::now();
    ConflictMetrics metrics;
    switch (m.kind) {
        case ConflictKind::layout: metrics = run_layout_case(case_dir, m); break;
        case ConflictKind::power: metrics = run_power_case(case_dir, m); break;
        case ConflictKind::pairs: metrics = run_route_case(case_dir, m, true); break;
        case ConflictKind::negotiate: metrics = run_route_case(case_dir, m, false); break;
        case ConflictKind::dfm: metrics = run_dfm_case(case_dir, m); break;
    }
    metrics.runtime_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return metrics;
}

void compare_int_metric(const char* label, int cur, int base, bool higher_is_better,
                        bool& regressed, bool& improved, std::vector<std::string>& deltas) {
    if (cur == base) return;
    const bool worse = higher_is_better ? (cur < base) : (cur > base);
    if (worse) regressed = true;
    else improved = true;
    deltas.push_back(std::string(label) + " " + std::to_string(base) + "->" + std::to_string(cur));
}

void evaluate_against_baseline(const CaseManifest& m, SuiteCaseResult& res) {
    if (!res.baseline) {
        res.regressed = m.expect_pass && !res.current.passed;
        res.status = res.regressed ? "REGRESS" : (res.current.passed ? "PASS" : "NO_BASE");
        res.delta_summary = "no baseline";
        return;
    }
    const ConflictMetrics& cur = res.current;
    const ConflictMetrics& base = *res.baseline;
    std::vector<std::string> deltas;
    if (base.passed && !cur.passed) {
        res.regressed = true;
        deltas.push_back("pass->FAIL");
    } else if (!base.passed && cur.passed) {
        res.improved = true;
        deltas.push_back("+FAIL->PASS");
    }
    compare_int_metric("open", cur.open, base.open, false, res.regressed, res.improved, deltas);
    compare_int_metric("faults", cur.faults, base.faults, false, res.regressed, res.improved, deltas);
    compare_int_metric("dfm", cur.dfm_errors, base.dfm_errors, false, res.regressed, res.improved, deltas);
    compare_int_metric("coupled", cur.coupled, base.coupled, true, res.regressed, res.improved, deltas);
    if (cur.missing_mm > base.missing_mm + missing_mm_tol.value) {
        res.regressed = true;
        deltas.push_back("missing +" + format_fixed(cur.missing_mm - base.missing_mm) + "mm");
    } else if (cur.missing_mm + missing_mm_tol.value < base.missing_mm) {
        res.improved = true;
        deltas.push_back("missing -" + format_fixed(base.missing_mm - cur.missing_mm) + "mm");
    }
    if (m.kind == ConflictKind::layout && base.area_mm2 > 0.0 && cur.area_mm2 > 0.0) {
        if (cur.area_mm2 > base.area_mm2 * area_regress_ratio.value) {
            res.regressed = true;
            deltas.push_back("area +" + format_fixed((cur.area_mm2 / base.area_mm2 - 1.0) * percent_scale.value, 1) + "%");
        } else if (cur.area_mm2 + area_improve_eps.value < base.area_mm2) {
            res.improved = true;
            deltas.push_back("area -" + format_fixed((1.0 - cur.area_mm2 / base.area_mm2) * percent_scale.value, 1) + "%");
        }
    }
    if (res.regressed) res.improved = false;
    res.delta_summary = deltas.empty() ? std::string("=") : std::string();
    for (std::size_t i = 0; i < deltas.size(); ++i) {
        if (i > 0) res.delta_summary += ", ";
        res.delta_summary += deltas[i];
    }
    res.status = res.regressed ? "REGRESS" : (res.improved ? "IMPROVED" : (cur.passed ? "PASS" : "HOLD"));
}

std::string format_scorecard(const SuiteReport& report) {
    constexpr std::size_t cols = static_cast<std::size_t>(table_col_count.value);
    using Row = std::array<std::string, cols>;
    std::vector<Row> rows;
    rows.push_back({"CASE", "KIND", "TIER", "STATUS", "DELTA vs BASELINE", "TIME"});
    for (const SuiteCaseResult& c : report.cases) {
        rows.push_back({c.id, conflict_kind_name(c.kind), c.tier, c.status, c.delta_summary,
                        format_fixed(c.current.runtime_s) + "s"});
    }
    std::array<std::size_t, cols> widths{};
    for (const Row& r : rows) {
        for (std::size_t i = 0; i < cols; ++i) widths[i] = std::max(widths[i], r[i].size());
    }
    std::ostringstream oss;
    const auto emit_row = [&](const Row& r) {
        for (std::size_t i = 0; i < cols; ++i) {
            if (i > 0) oss << " | ";
            oss << r[i] << std::string(widths[i] - r[i].size(), ' ');
        }
        oss << "\n";
    };
    emit_row(rows.front());
    for (std::size_t i = 0; i < cols; ++i) {
        if (i > 0) oss << "-+-";
        oss << std::string(widths[i], '-');
    }
    oss << "\n";
    for (std::size_t r = 1; r < rows.size(); ++r) emit_row(rows[r]);
    oss << "CONFLICT SUITE: " << (report.passed ? "PASS" : "FAIL")
        << " (" << report.cases.size() << " cases, " << report.improved_count << " improved, "
        << report.regressed_count << " regressed, " << format_fixed(report.total_runtime_s) << "s)\n";
    return oss.str();
}

std::optional<fs::path> find_by_suffix(const fs::path& dir, const std::vector<std::string>& preferred_names,
                                       const std::string& suffix) {
    if (dir.empty() || !fs::is_directory(dir)) return std::nullopt;
    for (const std::string& exact : preferred_names) {
        const fs::path cand = dir / exact;
        if (fs::is_regular_file(cand)) return cand;
        const fs::path gz_cand(cand.string() + ".gz");
        if (fs::is_regular_file(gz_cand)) return gz_cand;
    }
    std::vector<fs::path> matches;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        const std::string fname = entry.path().filename().string();
        const bool match_plain = fname.size() >= suffix.size() &&
                                 fname.compare(fname.size() - suffix.size(), suffix.size(), suffix) == 0;
        const std::string gz_suffix = suffix + ".gz";
        const bool match_gz = fname.size() >= gz_suffix.size() &&
                              fname.compare(fname.size() - gz_suffix.size(), gz_suffix.size(), gz_suffix) == 0;
        if (match_plain || match_gz) matches.push_back(entry.path());
    }
    std::sort(matches.begin(), matches.end());
    if (!matches.empty()) return matches.front();
    return std::nullopt;
}

std::string read_auto_file(const fs::path& path) {
    const std::string raw = slurp_file(path);
    const std::string s = path.string();
    if (s.size() >= 3 && s.compare(s.size() - 3, 3, ".gz") == 0) return gzip_decompress(raw);
    return raw;
}

struct DiscoveredBundle {
    std::optional<std::string> pcb;
    std::optional<std::string> pro;
    std::optional<std::string> setup;
    std::optional<std::string> layout;
    std::optional<std::string> checkpoint;
    std::optional<JsonNode> meta;
};

DiscoveredBundle load_source_bundle(const PromoteOptions& opts) {
    DiscoveredBundle b;
    if (!opts.from_dir.empty() && fs::is_regular_file(opts.from_dir / "meta.json"))
        b.meta = parse_json_file((opts.from_dir / "meta.json").string());
    const auto resolve = [&](const fs::path& explicit_path, const std::vector<std::string>& names,
                             const std::string& suffix) -> std::optional<std::string> {
        if (!explicit_path.empty()) return read_auto_file(explicit_path);
        if (auto found = find_by_suffix(opts.from_dir, names, suffix)) return read_auto_file(*found);
        return std::nullopt;
    };
    const std::vector<std::string> pcb_names = opts.kind == ConflictKind::dfm
        ? std::vector<std::string>{"routed.kicad_pcb", "board.kicad_pcb", "planned.kicad_pcb"}
        : std::vector<std::string>{"planned.kicad_pcb", "board.kicad_pcb", "routed.kicad_pcb"};
    b.pcb = resolve(opts.pcb_file, pcb_names, ".kicad_pcb");
    b.pro = resolve(opts.pro_file, {"board.kicad_pro"}, ".kicad_pro");
    b.setup = resolve(opts.setup_file, {"route_setup.json"}, "route_setup.json");
    b.layout = resolve(opts.layout_file, {"layout.json"}, ".layout.json");
    b.checkpoint = resolve(opts.checkpoint_file, {"checkpoint.bin"}, ".bin");
    return b;
}

CaseManifest build_manifest_from_promote(const PromoteOptions& opts, const std::optional<JsonNode>& meta,
                                         bool did_crop) {
    CaseManifest m;
    m.id = opts.id;
    m.kind = opts.kind;
    m.tier = !opts.tier.empty() ? opts.tier : (did_crop ? "cropped" : "full");
    m.board = !opts.board.empty() ? opts.board : (meta ? string_field(*meta, "board") : std::string());
    m.target_nets = opts.target_nets;
    m.target_pins = opts.target_pins;
    m.only_nets = opts.only_nets;
    m.power_layers = !opts.power_layers.empty() ? opts.power_layers
                                                : (meta ? string_array_field(*meta, "power_layers") : std::vector<std::string>{});
    m.power_class = opts.power_class;
    if (meta && opts.power_class == "POWER") {
        const std::string mc = string_field(*meta, "power_class");
        if (!mc.empty()) m.power_class = mc;
    }
    m.power_seed = opts.power_seed ? opts.power_seed : (meta ? optional_u64_field(*meta, "power_seed") : std::nullopt);
    m.power_seeds = opts.power_seeds;
    m.layout_seed = opts.layout_seed;
    if (m.layout_seed == 0 && meta) {
        if (const auto ls = optional_u64_field(*meta, "layout_seed")) m.layout_seed = *ls;
    }
    m.layout_construct = opts.layout_construct || (meta && bool_field(*meta, "construct", false));
    m.layout_plan = opts.layout_plan || (meta && bool_field(*meta, "plan", false));
    m.layout_arrange = opts.layout_arrange || (meta && bool_field(*meta, "arrange", false));
    m.route_order = opts.route_order;
    m.passes = opts.passes;
    m.expect_pass = opts.expect_pass;
    return m;
}

}

std::string conflict_kind_name(ConflictKind kind) {
    switch (kind) {
        case ConflictKind::layout: return "layout";
        case ConflictKind::power: return "power";
        case ConflictKind::pairs: return "pairs";
        case ConflictKind::negotiate: return "negotiate";
        case ConflictKind::dfm: return "dfm";
    }
    return "negotiate";
}

std::optional<ConflictKind> parse_conflict_kind(const std::string& text) {
    if (text == "layout") return ConflictKind::layout;
    if (text == "power") return ConflictKind::power;
    if (text == "pairs") return ConflictKind::pairs;
    if (text == "negotiate") return ConflictKind::negotiate;
    if (text == "dfm") return ConflictKind::dfm;
    return std::nullopt;
}

std::string gzip_compress(const std::string& input) {
    z_stream zs{};
    const int init_rc = deflateInit2(&zs, static_cast<int>(gzip_compression_level.value), Z_DEFLATED,
                                     static_cast<int>(gzip_encode_window_bits.value),
                                     static_cast<int>(gzip_mem_level.value), Z_DEFAULT_STRATEGY);
    if (init_rc != Z_OK) throw std::runtime_error("gzip_compress: deflateInit2 failed");
    struct Guard {
        z_stream* s;
        ~Guard() { deflateEnd(s); }
    } guard{&zs};
    std::string out;
    std::vector<unsigned char> chunk(static_cast<std::size_t>(gzip_chunk_bytes.value));
    std::size_t offset = 0;
    const std::size_t max_u = static_cast<std::size_t>(std::numeric_limits<uInt>::max());
    int rc = Z_OK;
    do {
        const std::size_t rem = input.size() - offset;
        const uInt take = static_cast<uInt>(std::min(rem, max_u));
        const int flush = (offset + take >= input.size()) ? Z_FINISH : Z_NO_FLUSH;
        zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data() + offset));
        zs.avail_in = take;
        offset += take;
        do {
            zs.next_out = chunk.data();
            zs.avail_out = static_cast<uInt>(chunk.size());
            rc = deflate(&zs, flush);
            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
                throw std::runtime_error("gzip_compress: deflate failed");
            const std::size_t produced = chunk.size() - zs.avail_out;
            if (produced > 0) out.append(reinterpret_cast<const char*>(chunk.data()), produced);
        } while (zs.avail_out == 0);
    } while (rc != Z_STREAM_END);
    return out;
}

std::string gzip_decompress(const std::string& input) {
    if (input.empty()) throw std::runtime_error("gzip_decompress: empty input");
    z_stream zs{};
    if (inflateInit2(&zs, static_cast<int>(gzip_decode_window_bits.value)) != Z_OK)
        throw std::runtime_error("gzip_decompress: inflateInit2 failed");
    struct Guard {
        z_stream* s;
        ~Guard() { inflateEnd(s); }
    } guard{&zs};
    std::string out;
    std::vector<unsigned char> chunk(static_cast<std::size_t>(gzip_chunk_bytes.value));
    std::size_t offset = 0;
    const std::size_t max_u = static_cast<std::size_t>(std::numeric_limits<uInt>::max());
    int rc = Z_OK;
    while (rc != Z_STREAM_END) {
        if (zs.avail_in == 0 && offset < input.size()) {
            const uInt take = static_cast<uInt>(std::min(input.size() - offset, max_u));
            zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data() + offset));
            zs.avail_in = take;
            offset += take;
        }
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END)
            throw std::runtime_error("gzip_decompress: invalid or truncated gzip stream");
        const std::size_t produced = chunk.size() - zs.avail_out;
        if (produced > 0) out.append(reinterpret_cast<const char*>(chunk.data()), produced);
        if (rc == Z_OK && zs.avail_in == 0 && offset >= input.size() && produced == 0)
            throw std::runtime_error("gzip_decompress: unexpected end of gzip stream");
    }
    return out;
}

void capture_conflict_bundle(const std::filesystem::path& capture_root,
                             const std::string& board_name,
                             const std::string& stage_tag,
                             const std::map<std::string, std::string>& files,
                             const std::string& meta_json) {
    try {
        const char* disabled = std::getenv("SCHGEN_NO_CONFLICT_CAPTURE");
        if (disabled && disabled[0] != '\0' && std::string(disabled) != "0") return;
        if (capture_root.empty() || board_name.empty() || stage_tag.empty()) return;
        const fs::path dest = capture_root / board_name / stage_tag;
        fs::create_directories(dest);
        for (const auto& [fname, content] : files) {
            if (fname.empty() || content.empty()) continue;
            write_text_atomic(dest / fname, content);
        }
        if (!meta_json.empty()) write_text_atomic(dest / "meta.json", meta_json);
    } catch (...) {
    }
}

ConflictMetrics promote_conflict(const PromoteOptions& options) {
    if (options.id.empty()) throw std::runtime_error("conflict-promote: --id is required");
    DiscoveredBundle src = load_source_bundle(options);
    const bool wants_crop = options.kind != ConflictKind::layout &&
                            (!options.target_nets.empty() || !options.target_pins.empty());
    if (wants_crop) {
        if (!src.pcb || !src.pro)
            throw std::runtime_error("conflict-promote: cropping requires both .kicad_pcb and .kicad_pro files");
        CropRequest req;
        req.pcb_text = *src.pcb;
        req.project = parse_json_text(*src.pro, "promote_project");
        req.setup_json = src.setup.value_or(std::string());
        req.target_nets = options.target_nets;
        req.target_pins = options.target_pins;
        req.margin_mm = options.margin_mm;
        const CropResult cropped = crop_pcb_conflict(req);
        src.pcb = cropped.pcb_text;
        if (src.setup) src.setup = cropped.setup_json;
        src.checkpoint.reset();
    }
    const CaseManifest manifest = build_manifest_from_promote(options, src.meta, wants_crop);
    const fs::path case_dir = options.out_dir / options.id;
    fs::create_directories(case_dir);
    if (src.pcb) write_gzip_atomic(case_dir / "board.kicad_pcb.gz", *src.pcb);
    if (src.pro) write_gzip_atomic(case_dir / "board.kicad_pro.gz", *src.pro);
    if (src.setup) write_gzip_atomic(case_dir / "route_setup.json.gz", *src.setup);
    if (src.layout) write_gzip_atomic(case_dir / "layout.json.gz", *src.layout);
    if (src.checkpoint) write_gzip_atomic(case_dir / "checkpoint.bin.gz", *src.checkpoint);
    write_text_atomic(case_dir / "manifest.json", serialize_manifest(manifest));
    ConflictMetrics metrics;
    if (options.run_baseline) {
        metrics = execute_case(case_dir, manifest);
        write_text_atomic(case_dir / "baseline.json", serialize_metrics(metrics));
    }
    return metrics;
}

SuiteReport run_conflict_suite(const SuiteOptions& options) {
    if (!fs::exists(options.dir) || !fs::is_directory(options.dir))
        throw std::runtime_error("conflict-test: directory does not exist: " + options.dir.string());
    std::vector<std::pair<fs::path, CaseManifest>> discovered;
    for (const auto& entry : fs::directory_iterator(options.dir)) {
        if (!entry.is_directory()) continue;
        const fs::path mpath = entry.path() / "manifest.json";
        if (!fs::is_regular_file(mpath)) continue;
        discovered.emplace_back(entry.path(), parse_manifest(parse_json_file(mpath.string()), mpath.string()));
    }
    std::sort(discovered.begin(), discovered.end(),
              [](const auto& a, const auto& b) { return a.second.id < b.second.id; });
    std::set<std::string> matched_only;
    SuiteReport report;
    for (const auto& [case_dir, m] : discovered) {
        if (!options.only_ids.empty() && options.only_ids.count(m.id) == 0) continue;
        if (options.tier != "all" && m.tier != options.tier) continue;
        if (!options.kinds.empty() && options.kinds.count(m.kind) == 0) continue;
        matched_only.insert(m.id);
        SuiteCaseResult res;
        res.id = m.id;
        res.kind = m.kind;
        res.tier = m.tier;
        res.current = execute_case(case_dir, m);
        const fs::path bpath = case_dir / "baseline.json";
        if (fs::is_regular_file(bpath)) res.baseline = parse_metrics(parse_json_file(bpath.string()));
        evaluate_against_baseline(m, res);
        if (options.update_baseline && (!res.regressed || options.force_baseline)) {
            write_text_atomic(bpath, serialize_metrics(res.current));
            res.baseline_updated = true;
        }
        report.total_runtime_s += res.current.runtime_s;
        if (res.regressed) {
            ++report.regressed_count;
            report.passed = false;
        }
        if (res.improved) ++report.improved_count;
        report.cases.push_back(std::move(res));
    }
    for (const std::string& wanted : options.only_ids) {
        if (matched_only.count(wanted) == 0)
            throw std::runtime_error("conflict-test: --only case not found: " + wanted);
    }
    report.scorecard = format_scorecard(report);
    return report;
}

}
