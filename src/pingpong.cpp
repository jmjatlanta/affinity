// Round trip of one cache line between every pair of CPUs.
#include <map>
#include <random>

#include "common.hpp"

struct alignas(64) Line { std::atomic<uint32_t> v{0}; };

/// Add `samples` round-trip times to `ns`, each measured on a different line.
/// The time depends on the line, and for one line it also switches between about
/// 70 and 100 ns from one millisecond to the next. So spread the samples over many
/// lines and rounds, and report the spread along with the median.
static void round_trips(int a, int b, int samples, uint64_t seed, std::vector<double>& ns) {
    constexpr uint32_t kTrips = 5000;
    Mapping mem(2u << 20);  // zeroed, and so are the lines in it
    Line* lines = reinterpret_cast<Line*>(mem.data());
    std::vector<uint32_t> pick(size_t(samples) + 1);  // first sample is warm-up
    std::mt19937_64 rng(seed);
    for (auto& p : pick) p = uint32_t(rng() % ((2u << 20) / sizeof(Line)));
    std::thread peer([&] {
        pin(b);
        warm_up(20);
        uint32_t i = 0;  // never repeats, so a line picked twice does no harm
        for (uint32_t p : pick) {
            Line& ball = lines[p];
            for (uint32_t k = 0; k < kTrips; ++k, ++i) {
                while (ball.v.load(std::memory_order_acquire) != 2 * i + 1) {}
                ball.v.store(2 * i + 2, std::memory_order_release);
            }
        }
    });
    pin(a);
    warm_up(20);
    uint32_t i = 0;
    for (int s = 0; s <= samples; ++s) {
        Line& ball = lines[pick[size_t(s)]];
        const uint64_t t0 = now_ns();
        for (uint32_t k = 0; k < kTrips; ++k, ++i) {
            ball.v.store(2 * i + 1, std::memory_order_release);
            while (ball.v.load(std::memory_order_acquire) != 2 * i + 2) {}
        }
        if (s) ns.push_back(double(now_ns() - t0) / kTrips);
    }
    peer.join();
}

int cmd_pingpong(const Args& a) {
    const CpuList cpus = a.cpus.empty() ? get_affinity() : a.cpus;
    puts("cpu_a,cpu_b,round_trip_ns,ns_p10,ns_p90");
    std::map<std::pair<size_t, size_t>, std::vector<double>> ns;
    for (int round = 0; round < a.rounds; ++round)
        for (size_t i = 0; i < cpus.size(); ++i)
            for (size_t j = i + 1; j < cpus.size(); ++j)
                round_trips(cpus[i], cpus[j], a.samples, uint64_t(round), ns[{i, j}]);
    for (const auto& [pair, v] : ns)
        printf("%d,%d,%.1f,%.1f,%.1f\n", cpus[pair.first], cpus[pair.second], percentile(v, .5),
               percentile(v, .1), percentile(v, .9));
    return 0;
}
