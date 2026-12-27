#include "schgen/perf_config.hpp"

#include "schgen/json.hpp"
#include "schgen/named_constant.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <thread>

namespace schgen {
namespace {

constexpr NamedConstant perf_default_core_fraction{"perf_default_core_fraction", 0.80, "ratio", "policy",
    "default ceiling on active CPU core usage to preserve desktop responsiveness and prevent host saturation"};
constexpr NamedConstant perf_min_core_fraction{"perf_min_core_fraction", 0.10, "ratio", "policy",
    "minimum configurable CPU core usage fraction accepted in perf.json"};
constexpr NamedConstant perf_max_core_fraction{"perf_max_core_fraction", 0.90, "ratio", "policy",
    "hard upper safety ceiling on CPU core usage fraction accepted in perf.json"};
[[maybe_unused]] constexpr std::array perf_config_local_registry{
    perf_default_core_fraction, perf_min_core_fraction, perf_max_core_fraction};

std::size_t detected_cores() {
    const unsigned int hw = std::thread::hardware_concurrency();
    return hw > 0 ? static_cast<std::size_t>(hw) : std::size_t{1};
}

std::size_t safe_thread_cap(double fraction, std::size_t performance_cores) {
    const double clamped = std::clamp(fraction, perf_min_core_fraction.value, perf_max_core_fraction.value);
    const std::size_t base = performance_cores > 0 ? std::min(performance_cores, detected_cores()) : detected_cores();
    return std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(static_cast<double>(base) * clamped)));
}

double read_number(const JsonNode& obj, const std::string& key, double fallback) {
    const JsonNode* node = object_field(obj, key);
    if (!node) return fallback;
    if (node->kind != JsonKind::Number || !std::isfinite(node->number_value))
        throw std::runtime_error("perf config: '" + key + "' must be a finite number");
    return node->number_value;
}

std::size_t read_count(const JsonNode& obj, const std::string& key, std::size_t fallback) {
    const JsonNode* node = object_field(obj, key);
    if (!node) return fallback;
    if (node->kind != JsonKind::Number || !std::isfinite(node->number_value) ||
        node->number_value < 0 || std::floor(node->number_value) != node->number_value)
        throw std::runtime_error("perf config: '" + key + "' must be a non-negative integer");
    return static_cast<std::size_t>(node->number_value);
}

bool read_bool(const JsonNode& obj, const std::string& key, bool fallback) {
    const JsonNode* node = object_field(obj, key);
    if (!node) return fallback;
    if (node->kind != JsonKind::Bool)
        throw std::runtime_error("perf config: '" + key + "' must be a boolean");
    return node->bool_value;
}

std::string read_string(const JsonNode& obj, const std::string& key, const std::string& fallback) {
    const JsonNode* node = object_field(obj, key);
    if (!node) return fallback;
    if (node->kind != JsonKind::String || node->string_value.empty())
        throw std::runtime_error("perf config: '" + key + "' must be a non-empty string");
    return node->string_value;
}

void parse_build_section(const JsonNode& build, PerfConfig& out) {
    reject_unknown_keys(build, {"cpu_arch", "thin_lto", "simd", "pgo", "allocator", "build_jobs"}, "perf config 'build'");
    out.build.cpu_arch = read_string(build, "cpu_arch", out.build.cpu_arch);
    out.build.thin_lto = read_bool(build, "thin_lto", out.build.thin_lto);
    out.build.simd = read_string(build, "simd", out.build.simd);
    out.build.pgo = read_string(build, "pgo", out.build.pgo);
    out.build.allocator = read_string(build, "allocator", out.build.allocator);
    const std::size_t jobs = read_count(build, "build_jobs", out.build.build_jobs);
    if (jobs > 0) out.build.build_jobs = jobs;
}

void parse_runtime_section(const JsonNode& runtime, PerfConfig& out) {
    reject_unknown_keys(runtime,
                        {"max_core_fraction", "performance_cores", "max_threads", "layout_threads",
                         "nested_balance_threads", "power_threads", "route_threads", "short_circuit_seed_power"},
                        "perf config 'runtime'");
    const double frac = read_number(runtime, "max_core_fraction", out.runtime.max_core_fraction);
    if (frac < perf_min_core_fraction.value || frac > perf_max_core_fraction.value)
        throw std::runtime_error("perf config: 'max_core_fraction' must be in [0.10, 0.90]");
    out.runtime.max_core_fraction = frac;
    out.runtime.performance_cores = read_count(runtime, "performance_cores", out.runtime.performance_cores);
    const std::size_t cap = safe_thread_cap(out.runtime.max_core_fraction, out.runtime.performance_cores);
    const std::size_t req_max = read_count(runtime, "max_threads", cap);
    out.runtime.max_threads = std::max<std::size_t>(1, std::min(req_max > 0 ? req_max : cap, cap));
    out.runtime.layout_threads = std::max<std::size_t>(
        1, std::min(read_count(runtime, "layout_threads", out.runtime.max_threads), out.runtime.max_threads));
    out.runtime.nested_balance_threads = std::max<std::size_t>(
        1, std::min(read_count(runtime, "nested_balance_threads", 1), out.runtime.max_threads));
    out.runtime.power_threads = std::max<std::size_t>(
        1, std::min(read_count(runtime, "power_threads", out.runtime.max_threads), out.runtime.max_threads));
    out.runtime.route_threads = std::max<std::size_t>(
        1, std::min(read_count(runtime, "route_threads", out.runtime.max_threads), out.runtime.max_threads));
    out.runtime.short_circuit_seed_power =
        read_bool(runtime, "short_circuit_seed_power", out.runtime.short_circuit_seed_power);
    out.build.build_jobs = std::max<std::size_t>(1, std::min(out.build.build_jobs, out.runtime.max_threads));
}

PerfConfig& stored_perf_config() {
    static PerfConfig config = default_perf_config();
    return config;
}

thread_local std::optional<std::uint64_t> current_route_seed;
std::atomic<std::size_t> g_active_extra_slots{0};
std::atomic<std::size_t> g_thread_budget_override{0};

std::size_t resolve_stage_workers(const PerfConfig& config, std::size_t stage_threads, std::size_t requested_threads) {
    const std::size_t cap = std::max<std::size_t>(1, std::min(config.runtime.max_threads, stage_threads));
    if (!config.source_file.empty()) return cap;
    return std::max<std::size_t>(1, std::min(requested_threads > 0 ? requested_threads : cap, cap));
}

}

ScopedRouteSeed::ScopedRouteSeed(std::uint64_t seed) : previous(current_route_seed) {
    current_route_seed = seed;
}

ScopedRouteSeed::~ScopedRouteSeed() {
    current_route_seed = previous;
}

std::optional<std::uint64_t> active_route_seed() {
    return current_route_seed;
}

ScopedWorkerSlot::ScopedWorkerSlot(std::atomic<std::size_t>* counter) noexcept
    : counter_(counter) {}

ScopedWorkerSlot::ScopedWorkerSlot(ScopedWorkerSlot&& other) noexcept
    : counter_(other.counter_) {
    other.counter_ = nullptr;
}

ScopedWorkerSlot& ScopedWorkerSlot::operator=(ScopedWorkerSlot&& other) noexcept {
    if (this != &other) {
        release();
        counter_ = other.counter_;
        other.counter_ = nullptr;
    }
    return *this;
}

ScopedWorkerSlot::~ScopedWorkerSlot() {
    release();
}

void ScopedWorkerSlot::release() noexcept {
    if (counter_ != nullptr) {
        counter_->fetch_sub(1, std::memory_order_acq_rel);
        counter_ = nullptr;
    }
}

ScopedThreadBudget::ScopedThreadBudget(std::size_t max_threads)
    : previous_(g_thread_budget_override.exchange(
          std::max<std::size_t>(1, max_threads), std::memory_order_acq_rel)) {}

ScopedThreadBudget::~ScopedThreadBudget() {
    g_thread_budget_override.store(previous_, std::memory_order_release);
}

std::size_t active_thread_budget() noexcept {
    const std::size_t ov = g_thread_budget_override.load(std::memory_order_acquire);
    if (ov > 0) return ov;
    return std::max<std::size_t>(1, active_perf_config().runtime.max_threads);
}

ScopedWorkerSlot try_acquire_worker_slot() noexcept {
    const std::size_t budget = std::max<std::size_t>(1, active_thread_budget());
    const std::size_t cap = budget - 1;
    if (cap == 0) return {};
    std::size_t cur = g_active_extra_slots.load(std::memory_order_relaxed);
    while (cur < cap) {
        if (g_active_extra_slots.compare_exchange_weak(
                cur, cur + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return ScopedWorkerSlot(&g_active_extra_slots);
        }
    }
    return {};
}

std::size_t PerfConfig::clamp_threads(std::size_t requested) const {
    const std::size_t cap = std::max<std::size_t>(1, runtime.max_threads);
    return std::max<std::size_t>(1, std::min(requested > 0 ? requested : cap, cap));
}

std::size_t PerfConfig::layout_threads_for(std::size_t requested_threads) const {
    return resolve_stage_workers(*this, runtime.layout_threads, requested_threads);
}

std::size_t PerfConfig::layout_workers_for(std::size_t requested_threads, std::size_t active_seeds) const {
    const std::size_t total_cap = source_file.empty() ? clamp_threads(requested_threads) : clamp_threads(runtime.max_threads);
    const std::size_t seeds = std::max<std::size_t>(1, active_seeds);
    const std::size_t per_seed_budget = std::max<std::size_t>(1, total_cap / seeds);
    return std::max<std::size_t>(1, std::min(per_seed_budget, runtime.nested_balance_threads));
}

std::size_t PerfConfig::power_workers_for(std::size_t requested_threads) const {
    return resolve_stage_workers(*this, runtime.power_threads, requested_threads);
}

std::size_t PerfConfig::route_workers_for(std::size_t requested_threads) const {
    return resolve_stage_workers(*this, runtime.route_threads, requested_threads);
}

std::size_t PerfConfig::route_batch_workers_for(std::size_t requested_threads, std::size_t orders_per_board) const {
    const std::size_t route_cap = route_workers_for(requested_threads);
    const std::size_t orders = std::max<std::size_t>(1, std::min(orders_per_board, route_cap));
    const std::size_t total_cap = source_file.empty() ? clamp_threads(requested_threads) : clamp_threads(runtime.max_threads);
    const std::size_t per_board_budget = std::max<std::size_t>(1, total_cap / orders);
    return std::max<std::size_t>(1, std::min(route_cap, per_board_budget));
}

PerfConfig default_perf_config() {
    PerfConfig out;
    out.runtime.max_core_fraction = perf_default_core_fraction.value;
    const std::size_t cap = safe_thread_cap(out.runtime.max_core_fraction, 0);
    out.build.build_jobs = cap;
    out.runtime.max_threads = cap;
    out.runtime.layout_threads = cap;
    out.runtime.nested_balance_threads = 1;
    out.runtime.power_threads = cap;
    out.runtime.route_threads = cap;
    out.runtime.short_circuit_seed_power = true;
    return out;
}

PerfConfig load_perf_config(const std::filesystem::path& file) {
    const JsonNode doc = parse_json_file(file.string());
    if (doc.kind != JsonKind::Object) throw std::runtime_error("perf config root must be a JSON object");
    reject_unknown_keys(doc, {"schema", "profile", "build", "runtime"}, "perf config");
    const std::string schema = read_string(doc, "schema", "");
    if (schema != "schgen.perf/1") throw std::runtime_error("perf config: 'schema' must be 'schgen.perf/1'");
    PerfConfig out = default_perf_config();
    out.source_file = std::filesystem::absolute(file);
    out.profile = read_string(doc, "profile", out.profile);
    if (const JsonNode* build = object_field(doc, "build")) {
        if (build->kind != JsonKind::Object) throw std::runtime_error("perf config: 'build' must be an object");
        parse_build_section(*build, out);
    }
    if (const JsonNode* runtime = object_field(doc, "runtime")) {
        if (runtime->kind != JsonKind::Object) throw std::runtime_error("perf config: 'runtime' must be an object");
        parse_runtime_section(*runtime, out);
    }
    return out;
}

void init_active_perf_config(const std::filesystem::path& explicit_file) {
    if (!explicit_file.empty()) {
        stored_perf_config() = load_perf_config(explicit_file);
        return;
    }
    if (const char* env_path = std::getenv("SCHGEN_PERF_CONFIG"); env_path && env_path[0] != '\0') {
        stored_perf_config() = load_perf_config(std::filesystem::path(env_path));
        return;
    }
    const std::filesystem::path local = std::filesystem::current_path() / default_perf_config_file;
    if (std::filesystem::exists(local)) {
        stored_perf_config() = load_perf_config(local);
        return;
    }
    stored_perf_config() = default_perf_config();
}

const PerfConfig& active_perf_config() {
    return stored_perf_config();
}

}
