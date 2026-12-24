#pragma once
#include <pthread.h>
#include <sched.h>
#include <x86intrin.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

// ---------------------------------------------------------------- affinity

using CpuList = std::vector<int>;

/// Restrict the calling thread to `cpus`. pid 0 means "this thread": on Linux
/// affinity is a per-thread property, not a per-process one.
inline void set_affinity(const CpuList& cpus) {
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c : cpus) {
        if (c < 0 || c >= CPU_SETSIZE) throw std::runtime_error("CPU number out of range");
        CPU_SET(c, &set);
    }
    if (sched_setaffinity(0, sizeof set, &set) != 0)
        throw std::system_error(errno, std::generic_category(), "sched_setaffinity");
}
inline void pin(int cpu) { set_affinity({cpu}); }

inline CpuList get_affinity() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) != 0)
        throw std::system_error(errno, std::generic_category(), "sched_getaffinity");
    CpuList out;
    for (int c = 0; c < CPU_SETSIZE; ++c)
        if (CPU_ISSET(c, &set)) out.push_back(c);
    return out;
}

/// Parse the kernel's list format, e.g. "0-3,8,10-11".
CpuList parse_cpus(const std::string& s);

// ---------------------------------------------------------------- timing

inline uint64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// Current core clock in GHz, measured without perf counters or privileges.
///
/// A chain of dependent register-register adds runs at one add per core cycle,
/// so adds/ns == GHz. (add reg,imm would not do: recent P-cores fold small
/// immediates at rename and run the chain faster than one per cycle.)
/// An interrupt can only make the result too low, so take the best of three.
inline double measure_ghz(uint64_t loops = 400) {
    double best = 0;
    for (int rep = 0; rep < 3; ++rep) {
        uint64_t a = 1, b = 3, n = loops;
        const uint64_t t0 = now_ns();
        asm volatile(
            "1:\n\t"
            ".rept 100\n\t"
            "add %[b], %[a]\n\t"
            ".endr\n\t"
            "dec %[n]\n\t"
            "jnz 1b\n\t"
            : [a] "+r"(a), [n] "+r"(n) : [b] "r"(b) : "cc");
        const uint64_t t1 = now_ns();
        best = std::max(best, double(loops * 100) / double(t1 - t0));
    }
    return best;
}

/// Spin so the governor has raised the clock before anything is measured.
inline void warm_up(int ms = 100) {
    const uint64_t end = now_ns() + uint64_t(ms) * 1'000'000;
    while (now_ns() < end) measure_ghz();
}

// ---------------------------------------------------------------- statistics

/// Nearest-rank percentile of already sorted values, p in [0,1].
inline double percentile_sorted(const std::vector<double>& v, double p) {
    if (v.empty()) return 0;
    return v[size_t(p * double(v.size() - 1) + 0.5)];
}
inline double percentile(std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return percentile_sorted(v, p);
}

// ---------------------------------------------------------------- memory

/// 2 MiB-aligned anonymous mapping that asks for huge pages, so that cache
/// misses are not mixed up with TLB misses.
class Mapping {
public:
    explicit Mapping(size_t bytes);
    ~Mapping();
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    char* data() const { return data_; }
    void make_executable();
private:
    void* base_ = nullptr;
    size_t mapped_ = 0, size_ = 0;
    char* data_ = nullptr;
};

/// Pointer chain visiting every 64-byte line of a buffer once, in random
/// order, then returning to the start. Every load depends on the previous one
/// and the order defeats the prefetchers, so time per step is load latency.
class ChaseBuffer {
public:
    explicit ChaseBuffer(size_t bytes);
    size_t lines() const { return lines_; }
    void run(uint64_t steps) {
        void** p = cursor_;
        for (uint64_t i = 0; i < steps; ++i) {
            p = static_cast<void**>(*p);
            asm volatile("" : "+r"(p));
        }
        cursor_ = p;
    }
    void* cursor() const { return cursor_; }
private:
    size_t lines_;
    Mapping mem_;
    void** cursor_;
};

/// Random cyclic visiting order over n items: next[i] follows i.
std::vector<uint32_t> random_cycle(size_t n, uint64_t seed = 42);

// ---------------------------------------------------------------- load

/// Background threads burning CPU with vector FMA (or scalar maths if the CPU
/// lacks it).
class Hogs {
public:
    /// n threads, each allowed to run anywhere in `allowed`.
    Hogs(int n, const CpuList& allowed);
    /// One thread pinned to each CPU.
    explicit Hogs(const CpuList& one_per_cpu);
    ~Hogs();
private:
    void start(const CpuList& allowed);
    std::atomic<bool> stop_{false};
    std::vector<std::thread> threads_;
};

// ---------------------------------------------------------------- subcommands

struct Args {
    int cpu = 0;
    int partner = -1;
    int seconds = 5;
    int runs = 40;
    int rounds = 5;
    int samples = 21;
    CpuList reserved;       // CPUs that background load is kept away from
    CpuList cpus;           // CPUs to iterate over (default: all allowed)
    std::string label;
};

int cmd_dcache(const Args&);
int cmd_icache(const Args&);
int cmd_pingpong(const Args&);
int cmd_migrate(const Args&);
int cmd_placement(const Args&);
int cmd_latency(const Args&);
int cmd_jitter(const Args&);
int cmd_thermal(const Args&);
bool selftest_cache();
