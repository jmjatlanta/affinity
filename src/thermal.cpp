// Clock of one pinned CPU over time while the rest of the package goes from
// idle, to fully loaded, to idle again.
#include <filesystem>

#include "common.hpp"

static std::string package_temp_path() {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/sys/class/thermal", ec)) {
        std::string type;
        std::ifstream(e.path() / "type") >> type;
        if (type == "x86_pkg_temp") return e.path() / "temp";
    }
    return {};
}
static long read_long(const std::string& path) {
    long v = -1;
    if (!path.empty()) std::ifstream(path) >> v;
    return v;
}

int cmd_thermal(const Args& a) {
    const CpuList all = get_affinity();
    const std::string temp = package_temp_path();
    const std::string throttle = "/sys/devices/system/cpu/cpu" + std::to_string(a.cpu) +
                                 "/thermal_throttle/package_throttle_count";
    CpuList others;
    for (int c : all) if (c != a.cpu) others.push_back(c);
    pin(a.cpu);
    puts("t_s,phase,ghz,pkg_temp_c,package_throttle_count");
    const uint64_t start = now_ns();
    for (const char* phase : {"alone", "all CPUs busy", "alone again"}) {
        std::unique_ptr<Hogs> hogs;
        if (std::string(phase) == "all CPUs busy") hogs = std::make_unique<Hogs>(others);
        const uint64_t end = now_ns() + uint64_t(a.seconds) * 1'000'000'000;
        while (now_ns() < end) {
            // Keep the CPU busy for the whole interval; report the median clock.
            std::vector<double> g;
            const uint64_t next = now_ns() + 500'000'000;
            while (now_ns() < next) g.push_back(measure_ghz(2000));
            const long t = read_long(temp);
            printf("%.2f,%s,%.3f,%.1f,%ld\n", double(now_ns() - start) / 1e9, phase,
                   percentile(g, .5), t < 0 ? -1.0 : double(t) / 1000, read_long(throttle));
        }
    }
    return 0;
}
