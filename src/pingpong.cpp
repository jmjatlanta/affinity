// Round trip of one cache line between every pair of CPUs.
#include "common.hpp"

struct alignas(64) Line { std::atomic<uint32_t> v{0}; };

static double round_trip_ns(int a, int b, int samples) {
    constexpr uint32_t kTrips = 5000;
    Line ball;
    const uint32_t total = uint32_t(samples + 1) * kTrips;  // first sample is warm-up
    std::thread peer([&] {
        pin(b);
        warm_up(20);
        for (uint32_t i = 0; i < total; ++i) {
            while (ball.v.load(std::memory_order_acquire) != 2 * i + 1) {}
            ball.v.store(2 * i + 2, std::memory_order_release);
        }
    });
    pin(a);
    warm_up(20);
    std::vector<double> ns;
    uint32_t i = 0;
    for (int s = 0; s <= samples; ++s) {
        const uint64_t t0 = now_ns();
        for (uint32_t k = 0; k < kTrips; ++k, ++i) {
            ball.v.store(2 * i + 1, std::memory_order_release);
            while (ball.v.load(std::memory_order_acquire) != 2 * i + 2) {}
        }
        if (s) ns.push_back(double(now_ns() - t0) / kTrips);
    }
    peer.join();
    return percentile(ns, .5);
}

int cmd_pingpong(const Args& a) {
    const CpuList cpus = a.cpus.empty() ? get_affinity() : a.cpus;
    puts("cpu_a,cpu_b,round_trip_ns");
    for (size_t i = 0; i < cpus.size(); ++i)
        for (size_t j = i + 1; j < cpus.size(); ++j)
            printf("%d,%d,%.1f\n", cpus[i], cpus[j], round_trip_ns(cpus[i], cpus[j], a.samples));
    return 0;
}
