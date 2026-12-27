#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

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

class ScopedWorkerSlot {
public:
    ScopedWorkerSlot() = default;
    explicit ScopedWorkerSlot(std::atomic<std::size_t>* counter) noexcept;
    ScopedWorkerSlot(ScopedWorkerSlot&& other) noexcept;
    ScopedWorkerSlot& operator=(ScopedWorkerSlot&& other) noexcept;
    ScopedWorkerSlot(const ScopedWorkerSlot&) = delete;
    ScopedWorkerSlot& operator=(const ScopedWorkerSlot&) = delete;
    ~ScopedWorkerSlot();
    explicit operator bool() const noexcept { return counter_ != nullptr; }
    void release() noexcept;

private:
    std::atomic<std::size_t>* counter_ = nullptr;
};

class ScopedThreadBudget {
public:
    explicit ScopedThreadBudget(std::size_t max_threads);
    ~ScopedThreadBudget();
    ScopedThreadBudget(const ScopedThreadBudget&) = delete;
    ScopedThreadBudget& operator=(const ScopedThreadBudget&) = delete;

private:
    std::size_t previous_ = 0;
};

std::size_t active_thread_budget() noexcept;
ScopedWorkerSlot try_acquire_worker_slot() noexcept;

namespace detail {

struct FutureJoiner {
    std::vector<std::future<void>> futures;
    ~FutureJoiner() {
        for (auto& f : futures) {
            if (f.valid()) f.wait();
        }
    }
};

inline std::vector<ScopedWorkerSlot> acquire_worker_slots(std::size_t target_extra) {
    std::vector<ScopedWorkerSlot> slots;
    slots.reserve(target_extra);
    while (slots.size() < target_extra) {
        ScopedWorkerSlot slot = try_acquire_worker_slot();
        if (!slot) break;
        slots.push_back(std::move(slot));
    }
    return slots;
}

}

template <class CallerCtx, class MakeCtx, class Work>
void run_parallel_indexed(std::size_t count, std::size_t max_workers,
                          CallerCtx& caller_ctx, MakeCtx&& make_ctx, Work&& work) {
    if (count == 0) return;
    auto slots = (count > 1 && max_workers > 1)
        ? detail::acquire_worker_slots(std::min(count, max_workers) - 1)
        : std::vector<ScopedWorkerSlot>{};
    if (slots.empty()) {
        for (std::size_t i = 0; i < count; ++i) work(i, caller_ctx);
        return;
    }
    using WorkerCtx = std::decay_t<std::invoke_result_t<MakeCtx&>>;
    std::vector<WorkerCtx> ctxs;
    ctxs.reserve(slots.size());
    for (std::size_t h = 0; h < slots.size(); ++h) ctxs.push_back(make_ctx());
    std::atomic<std::size_t> next{0};
    std::exception_ptr first_err;
    detail::FutureJoiner joiner;
    joiner.futures.reserve(slots.size());
    try {
        for (std::size_t h = 0; h < slots.size(); ++h) {
            joiner.futures.push_back(std::async(
                std::launch::async,
                [slot = std::move(slots[h]), ctx = std::move(ctxs[h]), &next, count, &work]() mutable {
                    ScopedWorkerSlot owned = std::move(slot);
                    for (;;) {
                        const std::size_t i = next.fetch_add(1, std::memory_order_relaxed);
                        if (i >= count) break;
                        work(i, ctx);
                    }
                }));
        }
        slots.clear();
        for (;;) {
            const std::size_t i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= count) break;
            work(i, caller_ctx);
        }
    } catch (...) {
        slots.clear();
        first_err = std::current_exception();
    }
    for (auto& f : joiner.futures) {
        try {
            if (f.valid()) f.get();
        } catch (...) {
            if (!first_err) first_err = std::current_exception();
        }
    }
    if (first_err) std::rethrow_exception(first_err);
}

inline constexpr const char* default_perf_config_file = "perf.json";

PerfConfig default_perf_config();
PerfConfig load_perf_config(const std::filesystem::path& file);
void init_active_perf_config(const std::filesystem::path& explicit_file);
const PerfConfig& active_perf_config();

}
