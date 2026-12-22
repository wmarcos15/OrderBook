#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

#ifdef __APPLE__
#include <dlfcn.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <unistd.h>
#else
#include <ctime>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace platform {

// Counters of the whole process; cycles and pcycles are 0 where the system has none
struct Counters {
    std::uint64_t cycles {0};
    std::uint64_t pcycles {0};
    std::uint64_t instructions {0};
    std::uint64_t cpuNs {0};
};

// Counters of the calling thread. When the system has no per-thread counters, cycles holds
// ticks and inCycles is false.
struct SelfCounts {
    std::uint64_t instructions {0};
    std::uint64_t cycles {0};
    bool inCycles {false};
};

// Fastest monotonic timestamp: the arm64 virtual counter (24 MHz on Apple silicon),
// clock_gettime in nanoseconds elsewhere
inline std::uint64_t ticks() {
#if defined(__aarch64__)
    std::uint64_t t;
    asm volatile("isb\n mrs %0, cntvct_el0" : "=r"(t) :: "memory");
    return t;
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL + static_cast<std::uint64_t>(ts.tv_nsec);
#endif
}

inline double tickHz() {
#if defined(__aarch64__)
    std::uint64_t f;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return static_cast<double>(f);
#else
    return 1e9;
#endif
}

inline Counters processCounters() {
    Counters counters;
#ifdef __APPLE__
    rusage_info_v6 info {};
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t*>(&info)) != 0) return counters;

    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);

    counters.cycles = info.ri_cycles;
    counters.pcycles = info.ri_pcycles;
    counters.instructions = info.ri_instructions;
    counters.cpuNs = (info.ri_user_time + info.ri_system_time) * timebase.numer / timebase.denom;
#else
    rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) != 0) return counters;

    auto toNs = [](const timeval& tv) {
        return static_cast<std::uint64_t>(tv.tv_sec) * 1'000'000'000ULL + static_cast<std::uint64_t>(tv.tv_usec) * 1'000ULL;
    };
    counters.cpuNs = toNs(usage.ru_utime) + toNs(usage.ru_stime);
#endif
    return counters;
}

// thread_selfcounts is a private call: found with dlsym, and the ticks fallback is used when it is missing
// or counts no cycles, as on Intel virtual machines
inline SelfCounts selfCounts() {
#ifdef __APPLE__
    using SelfCountsFn = int (*)(int, void*, std::size_t);
    static const SelfCountsFn fn = reinterpret_cast<SelfCountsFn>(dlsym(RTLD_DEFAULT, "thread_selfcounts"));

    if (fn) {
        std::uint64_t values[2] {};
        if (fn(1, values, sizeof values) == 0 && values[1] != 0) return {values[0], values[1], true};
    }
#endif
    return {0, ticks(), false};
}

inline std::uint32_t cpuNumber() {
#ifdef __APPLE__
    std::size_t n {0};
    pthread_cpu_number_np(&n);
    return static_cast<std::uint32_t>(n);
#else
    int n = sched_getcpu();
    return n < 0 ? 0 : static_cast<std::uint32_t>(n);
#endif
}

// Physical memory the process is charged for; 0 when it cannot be read
inline std::uint64_t footprintBytes() {
#ifdef __APPLE__
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
#else
    std::FILE* file = std::fopen("/proc/self/statm", "r");
    if (!file) return 0;

    unsigned long long size {0}, resident {0};
    int fields = std::fscanf(file, "%llu %llu", &size, &resident);
    std::fclose(file);
    if (fields != 2) return 0;

    return resident * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
#endif
}

inline void setHighQoS() {
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

}
