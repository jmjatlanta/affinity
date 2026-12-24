#include <sys/mman.h>
#include <immintrin.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <numeric>
#include <random>
#include <sstream>

#include "common.hpp"

// ---------------------------------------------------------------- helpers

CpuList parse_cpus(const std::string& s) {
    CpuList out;
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',')) {
        const auto dash = part.find('-');
        const int lo = std::stoi(part);
        const int hi = dash == std::string::npos ? lo : std::stoi(part.substr(dash + 1));
        for (int c = lo; c <= hi; ++c) out.push_back(c);
    }
    return out;
}

static constexpr size_t kHuge = 2u << 20;

Mapping::Mapping(size_t bytes) : size_((bytes + kHuge - 1) / kHuge * kHuge) {
    mapped_ = size_ + kHuge;
    base_ = mmap(nullptr, mapped_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base_ == MAP_FAILED) throw std::system_error(errno, std::generic_category(), "mmap");
    data_ = reinterpret_cast<char*>((reinterpret_cast<uintptr_t>(base_) + kHuge - 1) & ~(kHuge - 1));
    madvise(data_, size_, MADV_HUGEPAGE);  // best effort
    memset(data_, 0, size_);
}
Mapping::~Mapping() { munmap(base_, mapped_); }
void Mapping::make_executable() {
    if (mprotect(data_, size_, PROT_READ | PROT_EXEC) != 0)
        throw std::system_error(errno, std::generic_category(), "mprotect");
}

std::vector<uint32_t> random_cycle(size_t n, uint64_t seed) {
    std::vector<uint32_t> order(n), next(n);
    std::iota(order.begin(), order.end(), 0u);
    std::mt19937_64 rng(seed);
    std::shuffle(order.begin() + 1, order.end(), rng);  // item 0 stays first
    for (size_t i = 0; i < n; ++i) next[order[i]] = order[(i + 1) % n];
    return next;
}

ChaseBuffer::ChaseBuffer(size_t bytes) : lines_(bytes / 64), mem_(bytes) {
    const auto next = random_cycle(lines_);
    for (size_t i = 0; i < lines_; ++i)
        *reinterpret_cast<void**>(mem_.data() + i * 64) = mem_.data() + size_t(next[i]) * 64;
    cursor_ = reinterpret_cast<void**>(mem_.data());
}

// ---------------------------------------------------------------- background load

__attribute__((target("avx2,fma"))) static void burn_fma(std::atomic<bool>& stop) {
    __m256d r[8];
    for (auto& x : r) x = _mm256_set1_pd(1.0);
    const __m256d m = _mm256_set1_pd(0.999999), a = _mm256_set1_pd(1e-6);
    while (!stop.load(std::memory_order_relaxed)) {
        for (int i = 0; i < 10000; ++i)
            for (auto& x : r) {
                x = _mm256_fmadd_pd(x, m, a);
                asm volatile("" : "+x"(x));
            }
    }
}
static void burn_scalar(std::atomic<bool>& stop) {
    double x = 1.0;
    while (!stop.load(std::memory_order_relaxed))
        for (int i = 0; i < 10000; ++i) {
            x = x * 0.999999 + 1e-6;
            asm volatile("" : "+x"(x));
        }
}
void Hogs::start(const CpuList& allowed) {
    threads_.emplace_back([this, allowed] {
        set_affinity(allowed);
        if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")) burn_fma(stop_);
        else burn_scalar(stop_);
    });
}
Hogs::Hogs(int n, const CpuList& allowed) { for (int i = 0; i < n; ++i) start(allowed); }
Hogs::Hogs(const CpuList& one_per_cpu) { for (int c : one_per_cpu) start({c}); }
Hogs::~Hogs() {
    stop_ = true;
    for (auto& t : threads_) t.join();
}

// ---------------------------------------------------------------- self test

static int cmd_selftest(const Args&) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
        failures += !ok;
    };
    const CpuList all = get_affinity();
    check(parse_cpus("0-3,8,10-11") == CpuList({0, 1, 2, 3, 8, 10, 11}), "CPU list parsing");

    bool pinned = true;
    for (int c : all) {
        pin(c);
        pinned = pinned && sched_getcpu() == c && get_affinity() == CpuList{c};
    }
    set_affinity(all);
    check(pinned, "pinning to every allowed CPU takes effect");

    bool threw = false;
    try { pin(CPU_SETSIZE - 1); } catch (const std::system_error&) { threw = true; }
    check(threw, "pinning to a CPU that does not exist is an error");

    ChaseBuffer buf(48 * 1024);
    void* start = buf.cursor();
    size_t len = 0;
    do { buf.run(1); ++len; } while (buf.cursor() != start && len < 100000);
    check(len == buf.lines(), "pointer chase visits every line exactly once");
    check(selftest_cache(), "generated code executes the expected number of blocks");

    const double ghz = measure_ghz();
    check(ghz > 0.2 && ghz < 7.0, "clock estimate is plausible");
    return failures != 0;
}

// ---------------------------------------------------------------- CLI

static void usage() {
    fputs(
        "usage: affinity-bench <test> [options]      (CSV on stdout)\n\n"
        "  dcache     load latency vs. data working-set size\n"
        "  icache     instruction fetch cost vs. code size\n"
        "  pingpong   cache-line round trip between every pair of CPUs\n"
        "  migrate    cost of the first passes after moving to another CPU\n"
        "  placement  fixed work: floating vs. pinned, idle vs. loaded\n"
        "  latency    per-operation P50/P99/P99.9/max, same conditions as placement\n"
        "  jitter     interruptions seen by a spinning thread, same conditions\n"
        "  thermal    clock and temperature over time as load is added\n"
        "  selftest   check the bench itself\n\n"
        "  --cpu N         CPU under test (default 0)\n"
        "  --partner N     run the same workload on CPU N at the same time (dcache, icache)\n"
        "  --reserved L    CPUs kept free of background load, e.g. 2-3 (placement, latency, jitter)\n"
        "  --cpus L        CPUs to cover (pingpong, migrate targets, placement and latency pins)\n"
        "  --seconds N     duration of each phase (jitter, thermal)\n"
        "  --runs N        repetitions per round (placement, latency, migrate)\n"
        "  --rounds N      interleaved passes over everything measured (all but thermal)\n"
        "  --samples N     samples per point and round (dcache, icache, pingpong)\n"
        "  --label S       text for the CSV label column\n", stderr);
}

int main(int argc, char** argv) {
    const std::map<std::string, int (*)(const Args&)> commands = {
        {"dcache", cmd_dcache},     {"icache", cmd_icache},       {"pingpong", cmd_pingpong},
        {"migrate", cmd_migrate},   {"placement", cmd_placement}, {"jitter", cmd_jitter},
        {"thermal", cmd_thermal},   {"latency", cmd_latency},     {"selftest", cmd_selftest}};
    if (argc < 2 || !commands.count(argv[1])) { usage(); return 2; }
    try {
        Args a;
        for (int i = 2; i < argc; ++i) {
            const std::string k = argv[i];
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + k);
            const std::string v = argv[++i];
            if (k == "--cpu") a.cpu = std::stoi(v);
            else if (k == "--partner") a.partner = std::stoi(v);
            else if (k == "--reserved") a.reserved = parse_cpus(v);
            else if (k == "--cpus") a.cpus = parse_cpus(v);
            else if (k == "--seconds") a.seconds = std::max(1, std::stoi(v));
            else if (k == "--runs") a.runs = std::max(1, std::stoi(v));
            else if (k == "--rounds") a.rounds = std::max(1, std::stoi(v));
            else if (k == "--samples") a.samples = std::max(1, std::stoi(v));
            else if (k == "--label") a.label = v;
            else throw std::runtime_error("unknown option " + k);
        }
        setvbuf(stdout, nullptr, _IOLBF, 0);
        return commands.at(argv[1])(a);
    } catch (const std::exception& e) {
        fprintf(stderr, "affinity-bench: %s\n", e.what());
        return 1;
    }
}
