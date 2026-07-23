#pragma once
//
// Platform.hpp — best-effort control of the measurement environment.
//
// Clean latency numbers require pinning the thread, keeping it off the
// scheduler's whims, and stopping the pages from being reclaimed. What's
// available differs sharply by OS, and the benchmark prints exactly what it got
// so the reader can judge the numbers:
//
//   Linux : SCHED_FIFO, pthread affinity to an isolated core, mlockall. Pair
//           with the kernel cmdline in the README (isolcpus/nohz_full/rcu_nocbs)
//           and cpupower performance governor for production-grade isolation.
//   macOS : no isolcpus/SCHED_FIFO guarantees. We request the user-interactive
//           QoS class (which schedules onto Apple-Silicon P-cores), give an
//           affinity *hint*, and mlockall the address space. These are hints,
//           not guarantees — stated as such.
//
#include <string>
#include <cstdio>
#include <sched.h>
#include <pthread.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#  include <pthread/qos.h>
#  include <mach/thread_policy.h>
#  include <mach/thread_act.h>
#  include <mach/mach_init.h>   // mach_thread_self()
#endif

namespace lob {

struct EnvReport { std::string lines; };

inline void env_add(EnvReport& r, const char* label, const std::string& val) {
    r.lines += "  "; r.lines += label; r.lines += ": "; r.lines += val; r.lines += "\n";
}

// Lock the whole address space into RAM (no page faults mid-measurement).
inline bool lock_memory() {
#if defined(MCL_CURRENT)
    return mlockall(MCL_CURRENT | MCL_FUTURE) == 0;
#else
    return false;
#endif
}

// Pin/steer the calling thread to a fast, quiet core.
inline std::string pin_thread(int core) {
#if defined(__linux__)
    cpu_set_t set; CPU_ZERO(&set); CPU_SET(core, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0)
        return "pthread affinity -> core " + std::to_string(core);
    return "affinity failed";
#elif defined(__APPLE__)
    // Prefer P-cores via QoS, plus an affinity tag hint (advisory on AS).
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    thread_affinity_policy_data_t pol = { core + 1 };
    thread_policy_set(mach_thread_self(), THREAD_AFFINITY_POLICY,
                      (thread_policy_t)&pol, THREAD_AFFINITY_POLICY_COUNT);
    return "QoS=USER_INTERACTIVE (P-core), affinity hint tag " +
           std::to_string(core + 1) + " (advisory on Apple Silicon)";
#else
    (void)core; return "no pinning available";
#endif
}

// Ask for real-time scheduling priority.
inline std::string set_realtime() {
#if defined(__linux__)
    sched_param sp{}; sp.sched_priority = 80;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0)
        return "SCHED_FIFO prio 80";
    return "SCHED_FIFO denied (needs privilege); running SCHED_OTHER";
#else
    return "n/a (QoS used instead)";
#endif
}

} // namespace lob
