#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace schgen {

struct PerfBuildConfig {
    std::string cpu_arch = "portable";
    bool thin_lto = false;
    std::string simd = "auto";
    std::string pgo = "off";
    std::string allocator = "auto";
    std::size_t build_jobs = 1;
};

struct PerfRuntimeConfig {
    double max_core_fraction = 0.80;
    std::size_t performance_cores = 0;
    std::size_t max_threads = 1;
    std::size_t layout_threads = 1;
    std::size_t nested_balance_threads = 1;
    std::size_t power_threads = 1;
    std::size_t route_threads = 1;
    bool short_circuit_seed_power = true;
};

struct PerfConfig {
    std::string profile = "portable-default";
    std::filesystem::path source_file;
    PerfBuildConfig build;
    PerfRuntimeConfig runtime;

    std::size_t clamp_threads(std::size_t requested) const;
    std::size_t layout_threads_for(std::size_t requested_threads) const;
    std::size_t layout_workers_for(std::size_t requested_threads, std::size_t active_seeds) const;
    std::size_t power_workers_for(std::size_t requested_threads) const;
    std::size_t route_workers_for(std::size_t requested_threads) const;
    std::size_t route_batch_workers_for(std::size_t requested_threads, std::size_t orders_per_board) const;
};

struct ScopedRouteSeed {
    std::optional<std::uint64_t> previous;
    explicit ScopedRouteSeed(std::uint64_t seed);
    ~ScopedRouteSeed();
    ScopedRouteSeed(const ScopedRouteSeed&) = delete;
    ScopedRouteSeed& operator=(const ScopedRouteSeed&) = delete;
};

std::optional<std::uint64_t> active_route_seed();

inline constexpr const char* default_perf_config_file = "perf.json";

PerfConfig default_perf_config();
PerfConfig load_perf_config(const std::filesystem::path& file);
void init_active_perf_config(const std::filesystem::path& explicit_file);
const PerfConfig& active_perf_config();

}
