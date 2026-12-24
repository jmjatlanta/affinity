// The same thread floating, pinned, and pinned to a CPU nobody else may use,
// on an idle and on a busy machine.
#include <sys/resource.h>

#include <functional>
#include <set>

#include "common.hpp"

struct Condition { std::string name; CpuList mine; int hogs; CpuList hog_cpus; };

static std::vector<Condition> conditions(const Args& a) {
    const CpuList all = get_affinity();
    const int n = int(all.size());
    CpuList rest;
    for (int c : all)
        if (std::find(a.reserved.begin(), a.reserved.end(), c) == a.reserved.end()) rest.push_back(c);
    std::vector<Condition> v;
    v.push_back({"idle/floating", all, 0, {}});
    v.push_back({"idle/pinned", {a.cpu}, 0, {}});
    for (int c : a.cpus) v.push_back({"idle/pinned-cpu" + std::to_string(c), {c}, 0, {}});
    v.push_back({"busy/floating", all, n, all});
    v.push_back({"busy/pinned", {a.cpu}, n, all});
    if (!a.reserved.empty() && !rest.empty())
        v.push_back({"busy/pinned+reserved", {a.cpu}, n, rest});
    return v;
}

static void each_condition(const Args& a, const std::function<void(int, const Condition&)>& f) {
    // Interleaved rounds: one round shows only one of the placements the scheduler
    // might pick, and drift in temperature hits every condition alike.
    for (int round = 0; round < a.rounds; ++round)
    for (const auto& c : conditions(a)) {
        std::unique_ptr<Hogs> hogs;
        if (c.hogs) hogs = std::make_unique<Hogs>(c.hogs, c.hog_cpus);
        // A fresh thread per condition, so no scheduler history carries over.
        std::exception_ptr err;
        std::thread([&] {
            try { set_affinity(c.mine); warm_up(300); f(round, c); } catch (...) { err = std::current_exception(); }
        }).join();
        if (err) std::rethrow_exception(err);
        if (hogs) {  // let the package cool before the next condition
            hogs.reset();
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }
}

// One placement run is kChunks * kPasses passes over a buffer of kBytes.
static constexpr size_t kBytes = 32 * 1024;
static constexpr int kChunks = 500, kPasses = 60;
// One latency operation is a pass over a smaller buffer. 32 KiB fills an E-core's
// L1d exactly, so storing the samples would evict it and inflate every operation
// by about 20%. 24 KiB leaves room, and timing then costs under 3%.
static constexpr size_t kOpBytes = 24 * 1024;

/// Nanoseconds per TSC tick, measured against the monotonic clock.
static double measure_tick_ns() {
    const uint64_t c0 = __rdtsc(), n0 = now_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return double(now_ns() - n0) / double(__rdtsc() - c0);
}

int cmd_placement(const Args& a) {
    puts("round,condition,run,ms,cpus_used,cpu_changes,preemptions");
    each_condition(a, [&](int round, const Condition& c) {
        ChaseBuffer buf(kBytes);
        for (int r = 0; r < a.runs; ++r) {
            std::set<int> seen;
            int last = sched_getcpu(), changes = 0;
            rusage u0{}, u1{};
            getrusage(RUSAGE_THREAD, &u0);
            const uint64_t t0 = now_ns();
            for (int chunk = 0; chunk < kChunks; ++chunk) {
                buf.run(buf.lines() * kPasses);
                const int now = sched_getcpu();
                changes += now != last;
                last = now;
                seen.insert(now);
            }
            const double ms = double(now_ns() - t0) / 1e6;
            getrusage(RUSAGE_THREAD, &u1);
            printf("%d,%s,%d,%.3f,%zu,%d,%ld\n", round, c.name.c_str(), r, ms, seen.size(), changes,
                   u1.ru_nivcsw - u0.ru_nivcsw);
        }
    });
    return 0;
}

int cmd_latency(const Args& a) {
    // As many loads per run as placement, but every pass over the buffer is one
    // timed operation. Each timestamp ends one operation and starts the next, so
    // an interruption always lands in some operation and none goes unseen.
    const double tick_ns = measure_tick_ns();
    const size_t ops = size_t(a.runs) * kChunks * kPasses * kBytes / kOpBytes;

    puts("round,condition,ops,p50_us,p99_us,p999_us,max_us,cpu_changes,preemptions");
    each_condition(a, [&](int round, const Condition& c) {
        ChaseBuffer buf(kOpBytes);
        std::vector<double> lat(ops);  // touched here, so no page faults while timing
        buf.run(buf.lines() * kPasses);  // bring the buffer into L1 first
        rusage u0{}, u1{};
        getrusage(RUSAGE_THREAD, &u0);
        unsigned aux;
        uint64_t prev = __rdtscp(&aux);
        unsigned cpu = aux & 0xfff;  // Linux keeps the CPU number in the low 12 bits
        int changes = 0;
        for (double& l : lat) {
            buf.run(buf.lines());
            const uint64_t t = __rdtscp(&aux);
            l = double(t - prev);
            prev = t;
            changes += (aux & 0xfff) != cpu;
            cpu = aux & 0xfff;
        }
        getrusage(RUSAGE_THREAD, &u1);
        std::sort(lat.begin(), lat.end());
        auto us = [&](double p) { return percentile_sorted(lat, p) * tick_ns / 1000; };
        printf("%d,%s,%zu,%.3f,%.3f,%.3f,%.3f,%d,%ld\n", round, c.name.c_str(), ops, us(.5), us(.99),
               us(.999), us(1), changes, u1.ru_nivcsw - u0.ru_nivcsw);
    });
    return 0;
}

int cmd_jitter(const Args& a) {
    const double tick_ns = measure_tick_ns();

    puts("round,condition,seconds,gaps_per_s,lost_pct,p50_us,p99_us,p999_us,max_us,cpu_changes");
    each_condition(a, [&](int round, const Condition& c) {
        const uint64_t threshold = uint64_t(1000 / tick_ns);  // count gaps over 1 us
        std::vector<double> gaps;
        gaps.assign(1 << 20, 1.0);  // touch it now: page faults would count as gaps
        gaps.clear();
        int cpu = sched_getcpu(), changes = 0;
        const uint64_t start = __rdtsc(), end = start + uint64_t(a.seconds * 1e9 / tick_ns);
        uint64_t prev = start;
        while (prev < end) {
            unsigned aux;
            const uint64_t t = __rdtscp(&aux);
            if (t - prev > threshold) gaps.push_back(double(t - prev) * tick_ns / 1000);
            // Linux stores the CPU number in the low 12 bits of TSC_AUX.
            const int now = int(aux & 0xfff);
            if (now != cpu) { ++changes; cpu = now; }
            prev = t;
        }
        const double secs = double(prev - start) * tick_ns / 1e9;
        double lost = 0;
        for (double g : gaps) lost += g;
        printf("%d,%s,%.2f,%.1f,%.4f,%.2f,%.2f,%.2f,%.2f,%d\n", round, c.name.c_str(), secs, gaps.size() / secs,
               lost / 1e4 / secs, percentile(gaps, .5), percentile(gaps, .99),
               percentile(gaps, .999), percentile(gaps, 1), changes);
    });
    return 0;
}
