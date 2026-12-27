// SPDX-License-Identifier: GPL-3.0-or-later
#include "stats.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#ifdef __APPLE__
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif
#endif

void DxClusterStats::expire(Clock::time_point now) {
    while (!recent_.empty() && now - recent_.front().time >= std::chrono::minutes(1)) {
        const auto event = recent_.front().event;
        --counts_[event].minute;
        if (event == Cq) --counts_[Published].minute;
        recent_.pop_front();
    }
    spotsPerMinute.update(counts_[Published].minute);
}

void DxClusterStats::record(Event event, Clock::time_point now) {
    expire(now);
    recent_.push_back({now, event});
    const auto increment = [](Counts& counts) {
        ++counts.minute;
        ++counts.session;
    };
    increment(counts_[event]);
    if (event == Cq) increment(counts_[Published]);
    spotsPerMinute.update(counts_[Published].minute);
}

ProcessSample ProcessSample::read() {
    ProcessSample sample{std::chrono::steady_clock::now(), {}, {}};
    constexpr double mib = 1024.0 * 1024.0;
#ifdef _WIN32
    const auto process = GetCurrentProcess();
    FILETIME created, exited, kernel, user;
    if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        const auto ticks = [](FILETIME time) {
            return (static_cast<ULONGLONG>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        };
        sample.cpuSeconds = static_cast<double>(ticks(kernel) + ticks(user)) / 10000000.0;
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (GetProcessMemoryInfo(process, &memory, sizeof(memory)))
        sample.ramMiB = static_cast<double>(memory.WorkingSetSize) / mib;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        const auto seconds = [](timeval time) { return time.tv_sec + time.tv_usec / 1000000.0; };
        sample.cpuSeconds = seconds(usage.ru_utime) + seconds(usage.ru_stime);
    }
#ifdef __APPLE__
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        sample.ramMiB = info.resident_size / mib;
#elif defined(__linux__)
    std::ifstream statm("/proc/self/statm");
    unsigned long long pages, resident;
    const auto pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize > 0 && statm >> pages >> resident)
        sample.ramMiB = static_cast<double>(resident) * pageSize / mib;
#endif
#endif
    return sample;
}

SessionStats::SessionStats(ProcessSample first) : started(first.time), previous_(first) {
    ramMiB.update(first.ramMiB);
}

void SessionStats::sampleProcess(ProcessSample next, unsigned processors) {
    const double elapsed = std::chrono::duration<double>(next.time - previous_.time).count();
    std::optional<double> percent;
    if (elapsed > 0 && next.cpuSeconds && previous_.cpuSeconds && *next.cpuSeconds >= *previous_.cpuSeconds) {
        const double used = *next.cpuSeconds - *previous_.cpuSeconds;
        percent = std::clamp(100.0 * used / elapsed / std::max(1u, processors), 0.0, 100.0);
    }
    cpuPercent.update(percent);
    ramMiB.update(next.ramMiB);
    previous_ = next;
}

void SessionStats::observeSignal(std::optional<int> snrDb, int wpm) {
    if (snrDb) snr.observe(*snrDb);
    if (wpm > 0) speed.observe(wpm);
}

void SessionStats::updateSpectrum(std::size_t count, const SpectrumCalls& calls) {
    decoders.update(count);
    cqStations.update(calls.cqStations());
    callsigns.update(calls.total());
}
