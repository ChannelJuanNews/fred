#include "mac.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

#include <mach/mach.h>
#include <sys/mount.h>
#include <sys/sysctl.h>

namespace {
std::string output(const char* command) {
    std::string out;
    if (FILE* p = popen(command, "r")) {
        char buf[1024];
        while (std::fgets(buf, sizeof buf, p)) out += buf;
        pclose(p);
    }
    return out;
}

std::string text(const char* name) {
    char buf[256] = {};
    size_t size = sizeof buf - 1;
    return sysctlbyname(name, buf, &size, nullptr, 0) == 0 ? buf : "";
}

double gigabytes(double bytes, double unit) { return std::round(bytes / unit * 10) / 10; }
} // namespace

json mac_status(bool with_processes) {
    json out = {{"macos", text("kern.osproductversion")}, {"model", text("hw.model")}};

    struct statfs disk {};
    if (statfs("/System/Volumes/Data", &disk) == 0 || statfs("/", &disk) == 0) { // in the units Finder uses
        out["disk_total_gb"] = gigabytes(static_cast<double>(disk.f_blocks) * disk.f_bsize, 1e9);
        out["disk_free_gb"] = gigabytes(static_cast<double>(disk.f_bavail) * disk.f_bsize, 1e9);
    }

    uint64_t memory = 0;
    size_t size = sizeof memory;
    sysctlbyname("hw.memsize", &memory, &size, nullptr, 0);
    vm_statistics64 vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
        // What Activity Monitor calls memory used: apps, wired and compressed
        double pages = static_cast<double>(vm.internal_page_count) - vm.purgeable_count + vm.wire_count + vm.compressor_page_count;
        int level = 1; // what macOS itself thinks: 1 is fine, 2 is tight, 4 is critical
        size = sizeof level;
        sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &size, nullptr, 0);
        out["memory"] = level >= 4 ? "very tight" : level >= 2 ? "tight" : "fine";
        out["memory_total_gb"] = gigabytes(static_cast<double>(memory), 1 << 30);
        out["memory_used_gb"] = gigabytes(pages * static_cast<double>(vm_page_size), 1 << 30);
    }

    double load[3] = {};
    if (getloadavg(load, 3) == 3) out["load"] = {std::round(load[0] * 100) / 100, std::round(load[1] * 100) / 100, std::round(load[2] * 100) / 100};
    int cores = 0;
    size = sizeof cores;
    if (sysctlbyname("hw.ncpu", &cores, &size, nullptr, 0) == 0) out["cores"] = cores;
    timeval boot{};
    size = sizeof boot;
    if (sysctlbyname("kern.boottime", &boot, &size, nullptr, 0) == 0) out["up_hours"] = (std::time(nullptr) - boot.tv_sec) / 3600;

    std::string battery = output("/usr/bin/pmset -g batt");
    if (size_t percent = battery.find('%'); percent != std::string::npos) {
        size_t start = battery.find_last_not_of("0123456789", percent - 1) + 1;
        out["battery_percent"] = std::atoi(battery.c_str() + start);
        out["plugged_in"] = battery.find("AC Power") != std::string::npos;
    }

    if (with_processes) {
        std::istringstream lines(output("/bin/ps -Aceo pid=,pcpu=,rss=,comm= -r"));
        json list = json::array();
        for (std::string line; list.size() < 12 && std::getline(lines, line);) {
            std::istringstream in(line);
            long pid = 0;
            double cpu = 0, rss = 0;
            std::string name;
            in >> pid >> cpu >> rss;
            std::getline(in >> std::ws, name);
            list.push_back({{"pid", pid}, {"cpu_percent", cpu}, {"memory_mb", std::round(rss / 1024)}, {"name", scrub(name)}});
        }
        out["busiest"] = list;
    }
    return out;
}
