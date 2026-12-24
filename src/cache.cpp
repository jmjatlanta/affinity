// L1 data-cache and instruction-cache capacity sweeps.
#include <cstring>
#include <functional>
#include <iterator>
#include <map>

#include "common.hpp"

static const size_t kSizesKiB[] = {4,   8,   12,  16,  20,  24,   28,   32,   36,   40,   44,
                                   48,  52,  56,  60,  64,  72,   80,   96,   128,  192,  256,
                                   384, 512, 768, 1024, 1536, 2048, 3072, 4096, 6144, 8192,
                                   12288, 16384, 24576, 32768, 65536};

/// Samples of one point, collected over all rounds.
struct Samples { std::vector<double> ns, cyc, clk; };

/// Time `body(passes)`, which performs passes*ops operations, `samples` times,
/// and add the results to `out`.
/// The caller must already have warmed the caches with the full working set.
/// The clock is measured immediately before and after each sample so that ns can
/// be converted to core cycles even while the laptop changes frequency.
static void measure(const std::function<void(uint64_t)>& body, uint64_t ops, int samples, Samples& out) {
    body(1);
    uint64_t t0 = now_ns();
    body(1);
    const uint64_t one = std::max<uint64_t>(1, now_ns() - t0);
    const uint64_t passes = std::max<uint64_t>(1, 300'000 / one);  // about 0.3 ms per sample
    for (int s = 0; s < samples; ++s) {
        const double g0 = measure_ghz(100);
        body(1);  // the clock probe itself is tiny, but re-warm anyway
        t0 = now_ns();
        body(passes);
        const double t = double(now_ns() - t0) / double(passes * ops);
        const double g = (g0 + measure_ghz(100)) / 2;
        out.ns.push_back(t);
        out.cyc.push_back(t * g);
        out.clk.push_back(g);
    }
}

/// Let the L3 recover before a sweep. After a walk over a buffer much bigger than
/// L3, a Core Ultra 7 165U P-core needs about 100 cycles per load instead of 62 at
/// 8 MiB. Warming up for longer does not cure it; a short idle period does.
static void settle() {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    warm_up();
}

/// Runs a workload on another CPU for as long as the object lives.
class Partner {
public:
    Partner(int cpu, std::function<void(uint64_t)> body) {
        if (cpu < 0) return;
        t_ = std::thread([this, cpu, body = std::move(body)] {
            pin(cpu);
            while (!stop_.load(std::memory_order_relaxed)) { body(4); ready_ = true; }
        });
        while (!ready_) std::this_thread::yield();
    }
    ~Partner() { stop_ = true; if (t_.joinable()) t_.join(); }
private:
    std::atomic<bool> stop_{false}, ready_{false};
    std::thread t_;
};

static void print(const char* test, const Args& a, size_t kib, const Samples& s) {
    printf("%s,%s,%d,%d,%zu,%.4f,%.4f,%.4f,%.4f,%.3f\n", test, a.label.c_str(), a.cpu, a.partner,
           kib, percentile(s.ns, .5), percentile(s.cyc, .5), percentile(s.ns, .1),
           percentile(s.ns, .9), percentile(s.clk, .5));
}
static const char* kHeader =
    "test,label,cpu,partner,kib,ns_per_op,cycles_per_op,ns_p10,ns_p90,ghz\n";

int cmd_dcache(const Args& a) {
    pin(a.cpu);
    fputs(kHeader, stdout);
    // Whole sweeps are repeated, rather than taking more samples in one go: a
    // disturbance can outlast all of a point's samples, and each new buffer gets
    // new physical pages, which decide how it maps onto L2 and L3.
    std::map<size_t, Samples> points;
    for (int round = 0; round < a.rounds; ++round) {
      settle();
      for (size_t kib : kSizesKiB) {
        ChaseBuffer mine(kib * 1024), theirs(kib * 1024);
        Partner partner(a.partner, [&](uint64_t n) { theirs.run(n * theirs.lines()); });
        // An 8 MiB buffer takes several laps to settle into L3.
        mine.run((kib <= 16384 ? 8 : 2) * mine.lines());
        // On big buffers time a slice of the cycle, not all of it. Successive
        // slices continue around the cycle, so each line is still reused only
        // after every other line has been touched.
        const uint64_t slice = std::min<uint64_t>(mine.lines(), 16384);
        measure([&](uint64_t n) { mine.run(n * slice); }, slice, a.samples, points[kib]);
      }
    }
    for (const auto& [kib, s] : points) print("chase", a, kib, s);
    return 0;
}

// ---------------------------------------------------------------- generated code

/// Code of a chosen size, built at run time. Calling it with n executes the
/// whole body n times and returns the number of counted blocks.
class Code {
public:
    /// Blocks of `add rax,1 ; jmp next`, one every `stride` bytes, linked in
    /// random order.
    static std::unique_ptr<Code> jumps(size_t blocks, size_t stride) {
        auto c = std::unique_ptr<Code>(new Code(blocks * stride + 64));
        char* base = c->mem_.data();
        // The entry stub sits after the blocks: xor eax,eax ; jmp block 0
        char* entry = base + blocks * stride;
        char* p = entry;
        put(p, {0x31, 0xC0});
        jmp(p, base);
        // Loop tail: dec rdi ; jnz block 0 ; ret
        char* tail = p;
        put(p, {0x48, 0xFF, 0xCF, 0x0F, 0x85});
        rel32(p, base);
        put(p, {0xC3});
        const auto next = random_cycle(blocks);
        for (size_t i = 0; i < blocks; ++i) {
            char* q = base + i * stride;
            put(q, {0x48, 0x83, 0xC0, 0x01});  // add rax,1
            jmp(q, next[i] == 0 ? tail : base + size_t(next[i]) * stride);
        }
        c->finish(entry);
        return c;
    }
    /// Straight-line code: 4-byte NOPs filling `bytes`.
    static std::unique_ptr<Code> straight(size_t bytes) {
        auto c = std::unique_ptr<Code>(new Code(bytes + 64));
        char* base = c->mem_.data();
        char* p = base;
        while (p < base + bytes) put(p, {0x0F, 0x1F, 0x40, 0x00});  // nop dword [rax+0]
        put(p, {0x48, 0xFF, 0xCF, 0x0F, 0x85});                     // dec rdi ; jnz base
        rel32(p, base);
        put(p, {0xC3});
        c->finish(base);
        return c;
    }
    uint64_t run(uint64_t n) const { return fn_(n); }

private:
    explicit Code(size_t bytes) : mem_(bytes) {}
    static void put(char*& p, std::initializer_list<int> bytes) {
        for (int b : bytes) *p++ = char(b);
    }
    static void rel32(char*& p, const char* target) {
        const int32_t d = int32_t(target - (p + 4));
        memcpy(p, &d, 4);
        p += 4;
    }
    static void jmp(char*& p, const char* target) { put(p, {0xE9}); rel32(p, target); }
    void finish(char* entry) {
        mem_.make_executable();
        fn_ = reinterpret_cast<uint64_t (*)(uint64_t)>(entry);
    }
    Mapping mem_;
    uint64_t (*fn_)(uint64_t) = nullptr;
};

int cmd_icache(const Args& a) {
    pin(a.cpu);
    fputs(kHeader, stdout);
    // kib is the code footprint of the 64-byte-stride variant. jump16 executes
    // the same number of jumps packed into a quarter of the space: if a slowdown
    // came from the number of branches rather than the bytes of code, both
    // variants would show it.
    struct Variant { const char* name; std::function<std::unique_ptr<Code>(size_t)> make; size_t op_bytes; };
    const Variant variants[] = {
        {"jump64", [](size_t bytes) { return Code::jumps(bytes / 64, 64); }, 64},
        {"jump16", [](size_t bytes) { return Code::jumps(bytes / 64, 16); }, 64},
        {"straight", [](size_t bytes) { return Code::straight(bytes); }, 4},
    };
    std::map<size_t, Samples> points[std::size(variants)];
    for (int round = 0; round < a.rounds; ++round) {
      settle();
      for (size_t i = 0; i < std::size(variants); ++i)
        for (size_t kib : kSizesKiB) {
            const auto& v = variants[i];
            if (kib > 8192) break;
            const auto mine = v.make(kib * 1024), theirs = v.make(kib * 1024);
            Partner partner(a.partner, [&](uint64_t n) { theirs->run(n); });
            mine->run(2);
            measure([&](uint64_t n) { mine->run(n); }, kib * 1024 / v.op_bytes, a.samples,
                    points[i][kib]);
        }
    }
    for (size_t i = 0; i < std::size(variants); ++i)
        for (const auto& [kib, s] : points[i]) print(variants[i].name, a, kib, s);
    return 0;
}

bool selftest_cache() {
    return Code::jumps(1000, 64)->run(3) == 3000 && Code::jumps(1000, 16)->run(3) == 3000 &&
           Code::jumps(1, 64)->run(5) == 5 && (Code::straight(4096)->run(3), true);
}
