// What a move to another CPU costs: warm a buffer on the home CPU, move, and
// time the first passes over it on the new one.
#include "common.hpp"

int cmd_migrate(const Args& a) {
    const CpuList targets = a.cpus.empty() ? get_affinity() : a.cpus;
    constexpr int kPasses = 10;
    puts("home,target,kib,pass,ns_per_line_median,pass_ns_median");
    pin(a.cpu);
    warm_up();
    for (size_t kib : {16, 32, 48, 256, 1024}) {
        ChaseBuffer buf(kib * 1024);
        for (int target : targets) {
            std::vector<double> t[kPasses];
            for (int r = 0; r < a.runs; ++r) {
                pin(a.cpu);
                warm_up(2);
                buf.run(buf.lines() * 20);
                pin(target);  // target == home is the control: same syscall, no move
                for (auto& pass : t) {
                    const uint64_t t0 = now_ns();
                    buf.run(buf.lines());
                    pass.push_back(double(now_ns() - t0));
                }
            }
            for (int p = 0; p < kPasses; ++p) {
                const double med = percentile(t[p], .5);
                printf("%d,%d,%zu,%d,%.3f,%.0f\n", a.cpu, target, kib, p + 1,
                       med / double(buf.lines()), med);
            }
        }
    }
    return 0;
}
