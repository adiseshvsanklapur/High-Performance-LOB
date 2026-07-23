#pragma once
//
// Clock.hpp — portable high-resolution timing for latency measurement.
//
// The single most important thing this file gets right, and the thing the
// old benchmark got wrong, is the distinction between THROUGHPUT and LATENCY:
//
//   * Throughput is elapsed_time / op_count over a saturated loop. It is a
//     scalar. Reporting its reciprocal as "latency" is the classic tell that
//     no histogram was ever built.
//   * Latency is a per-operation distribution. To see the tail you must stamp
//     a timer before and after *individual* operations and record the deltas.
//
// This header provides the primitive for the second thing, plus honest
// bookkeeping about what the underlying counter can actually resolve.
//
// Platform notes (this is where honesty lives):
//   x86-64      : RDTSCP + LFENCE. Invariant TSC ticks at a fixed rate
//                 (~base clock), giving sub-nanosecond effective resolution.
//                 We calibrate ticks->ns against a wall clock.
//   arm64 Apple : CNTVCT_EL0 runs at CNTFRQ_EL0 == 24 MHz on M1/M2/M3, i.e.
//                 ~41.67 ns per tick. True cycle counts require the kperf PMU
//                 (root). Consequently, single-op MEDIAN latencies below ~42 ns
//                 are BELOW THIS COUNTER'S RESOLUTION and must not be reported
//                 as precise numbers. Tail latencies (rebases, page faults,
//                 cache-cold sweeps) are hundreds of ns and ARE resolvable.
//   arm64 other : same CNTVCT path; frequency read from CNTFRQ_EL0.
//   fallback    : std::chrono::steady_clock.
//
// The harness queries resolution_ns() and labels every reported percentile
// that falls below it as "sub-resolution" rather than inventing precision.
//
#include <cstdint>
#include <chrono>
#include <algorithm>
#include <vector>
#include <cstddef>

namespace lob {

// ---- Compiler barriers that survive -O3 ------------------------------------
// do_not_optimize forces the compiler to treat `v` as observable so it cannot
// delete the work that produced it. clobber() is a full compiler memory fence.
template <typename T>
inline void do_not_optimize(const T& v) {
#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" : : "r,m"(v) : "memory");
#else
    volatile const T& sink = v; (void)sink;
#endif
}
inline void clobber() {
#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" : : : "memory");
#endif
}

// ---- Raw counter reads ------------------------------------------------------
#if defined(__x86_64__) || defined(_M_X64)
#  include <x86intrin.h>
#  define LOB_TIMER_X86 1
inline uint64_t rdtsc_now() {
    unsigned aux;
    uint64_t t = __rdtscp(&aux);   // serializing w.r.t. prior instructions
    _mm_lfence();                  // stop later loads from hoisting above read
    return t;
}
#elif defined(__aarch64__)
#  define LOB_TIMER_ARM64 1
inline uint64_t arm_cntvct() {
    uint64_t v;
    // isb prevents the counter read from being speculated/reordered.
    asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v));
    return v;
}
inline uint64_t arm_cntfrq() {
    uint64_t v;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}
#endif

// ---- Clock: unified interface ----------------------------------------------
class Clock {
public:
    // A raw counter reading. Cheap; no unit attached.
    static inline uint64_t now() {
#if defined(LOB_TIMER_X86)
        return rdtsc_now();
#elif defined(LOB_TIMER_ARM64)
        return arm_cntvct();
#else
        return static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#endif
    }

    // Nanoseconds per counter tick. Established once at startup.
    static double ns_per_tick() { return instance().ns_per_tick_; }

    static double ticks_to_ns(double ticks) { return ticks * ns_per_tick(); }

    // Smallest interval the counter can represent, in ns. Percentiles below
    // this are reported as "<res" rather than as precise figures.
    static double resolution_ns() { return instance().ns_per_tick_; }

    // Measured cost of a back-to-back now();now() pair, in ticks. Subtract this
    // (its minimum, the noise floor) from every single-op sample.
    static double overhead_ticks() { return instance().overhead_ticks_; }
    static double overhead_ns() {
        return instance().overhead_ticks_ * instance().ns_per_tick_;
    }

    static const char* backend() { return instance().backend_; }

private:
    Clock() { calibrate(); }
    static Clock& instance() { static Clock c; return c; }

    void calibrate() {
#if defined(LOB_TIMER_X86)
        backend_ = "x86 rdtscp";
        // Calibrate ticks->ns against steady_clock over a short interval.
        const uint64_t t0 = rdtsc_now();
        const auto c0 = std::chrono::steady_clock::now();
        // Busy spin ~50 ms.
        while (std::chrono::steady_clock::now() - c0 <
               std::chrono::milliseconds(50)) { }
        const uint64_t t1 = rdtsc_now();
        const auto c1 = std::chrono::steady_clock::now();
        const double ns =
            std::chrono::duration<double, std::nano>(c1 - c0).count();
        ns_per_tick_ = ns / static_cast<double>(t1 - t0);
#elif defined(LOB_TIMER_ARM64)
        backend_ = "arm64 cntvct_el0";
        const double freq = static_cast<double>(arm_cntfrq());  // Hz
        ns_per_tick_ = 1e9 / freq;                              // e.g. 41.667 ns
#else
        backend_ = "std::chrono::steady_clock";
        // steady_clock counts in its own period; assume nanoseconds.
        ns_per_tick_ = 1.0;
#endif
        measure_overhead();
    }

    void measure_overhead() {
        constexpr int N = 200000;
        std::vector<uint64_t> d(N);
        for (int i = 0; i < N; ++i) {
            const uint64_t a = now();
            const uint64_t b = now();
            d[i] = b - a;
        }
        // The minimum is the true fixed overhead; larger samples are noise.
        overhead_ticks_ = static_cast<double>(*std::min_element(d.begin(), d.end()));
    }

    double ns_per_tick_ = 1.0;
    double overhead_ticks_ = 0.0;
    const char* backend_ = "unknown";
};

} // namespace lob
