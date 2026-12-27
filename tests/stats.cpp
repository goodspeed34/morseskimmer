// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/stats.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
const std::chrono::steady_clock::time_point start{};

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void processUsage() {
    SessionStats stats({start, 12.0, 96.0});
    check(!stats.cpuPercent.current && stats.ramMiB.peak == 96.0, "Unexpected initial resource values.");
    stats.sampleProcess({start + 2s, 14.0, 110.0}, 4);
    check(stats.cpuPercent.current == 25.0, "CPU must use elapsed time and all logical processors.");
    stats.sampleProcess({start + 3s, 14.5, 90.0}, 4);
    check(stats.cpuPercent.current == 12.5 && stats.cpuPercent.peak == 25.0, "CPU peak was lost.");
    check(stats.ramMiB.current == 90.0 && stats.ramMiB.peak == 110.0, "RAM peak was lost.");
    stats.sampleProcess({start + 4s, {}, {}}, 4);
    check(!stats.cpuPercent.current && !stats.ramMiB.current && stats.ramMiB.peak == 110.0,
          "A failed process query should leave peaks intact.");
    stats.sampleProcess({start + 5s, 18.0, 80.0}, 4);
    check(!stats.cpuPercent.current, "A missing CPU baseline produced a spurious sample.");
    stats.sampleProcess({start + 6s, 22.1, 80.0}, 4);
    check(stats.cpuPercent.peak == 100.0, "CPU can exceed total capacity.");
}

void cluster() {
    using Dx = DxClusterStats;
    DxClusterStats dx;
    dx.record(Dx::Published, start);
    dx.record(Dx::Cq, start + 1s);
    dx.record(Dx::Duplicate, start + 2s);
    dx.record(Dx::NonCq, start + 3s);
    dx.record(Dx::MissingInfo, start + 4s);
    dx.record(Dx::HistoryRequest, start + 5s);
    dx.expire(start + 59999ms);
    check(dx.spotsPerMinute.current == 2 && dx.counts(Dx::Published).session == 2 &&
          dx.counts(Dx::Cq).minute == 1, "Published and CQ spot totals disagree.");
    for (auto event : {Dx::Duplicate, Dx::NonCq, Dx::MissingInfo, Dx::HistoryRequest})
        check(dx.counts(event).minute == 1 && dx.counts(event).session == 1, "Lost a cluster event.");
    dx.expire(start + 60s);
    check(dx.spotsPerMinute.current == 1 && dx.counts(Dx::Cq).minute == 1, "Incorrect 60-second boundary.");
    dx.record(Dx::Published, start + 61s);
    check(dx.spotsPerMinute.current == 1 && dx.spotsPerMinute.peak == 2 && !dx.counts(Dx::Cq).minute,
          "Old spots inflated the current rate.");
    dx.expire(start + 121s);
    check(!dx.spotsPerMinute.current && dx.spotsPerMinute.peak == 2 && dx.counts(Dx::Published).session == 3 &&
          dx.counts(Dx::Cq).session == 1, "Idle time discarded session totals.");
    for (auto event : {Dx::Duplicate, Dx::NonCq, Dx::MissingInfo, Dx::HistoryRequest})
        check(!dx.counts(event).minute && dx.counts(event).session == 1, "Idle rates did not expire.");
    dx = {};
    check(!dx.counts(Dx::Published).session && !dx.spotsPerMinute.peak, "Reset left old cluster totals.");
}

void spectrum() {
    SessionStats stats({start, 2.0, 100.0});
    stats.observeSignal({}, 0);
    check(!stats.snr.minimum && !stats.speed.maximum, "Missing measurements were counted as zero.");
    stats.observeSignal(-11, 22);
    stats.observeSignal(0, 18);
    check(stats.snr.maximum == 0, "Zero dB is a valid SNR.");
    stats.observeSignal(31, 29);
    SpectrumCalls calls;
    calls.add("W1AW", false);
    calls.add("W1AW", true);
    calls.add("W1AW", false);
    calls.add("K1ABC", true);
    calls.add("K1ABC", true);
    calls.add("K2XYZ", false);
    stats.updateSpectrum(4, calls);
    check(stats.callsigns.current == 3 && stats.cqStations.current == 2, "Duplicate call or CQ upgrade miscounted.");
    SpectrumCalls fewer;
    fewer.add("W1AW", false);
    stats.updateSpectrum(1, fewer);
    check(stats.callsigns.current == 1 && stats.cqStations.current == 0, "Old CQ status survived a new snapshot.");
    stats.updateSpectrum(0, {});
    check(!stats.decoders.current && !stats.callsigns.current && !stats.cqStations.current,
          "An empty spectrum retained live counts.");
    check(stats.decoders.peak == 4 && stats.cqStations.peak == 2 && stats.callsigns.peak == 3,
          "Stopping reception lost spectrum peaks.");
    check(stats.snr.minimum == -11 && stats.snr.maximum == 31 && stats.speed.minimum == 18 && stats.speed.maximum == 29,
          "Signal range was lost.");
    stats.sampleProcess({start + 1s, 3.0, 120.0}, 2);
    stats = SessionStats({start + 2s, 4.0, 80.0});
    check(stats.started == start + 2s && !stats.decoders.peak && !stats.cqStations.peak && !stats.callsigns.peak &&
          !stats.snr.minimum && !stats.speed.maximum && !stats.cpuPercent.peak && stats.ramMiB.peak == 80.0,
          "Reset retained session statistics.");
}
}

int main() {
    try {
        processUsage();
        cluster();
        spectrum();
        const auto sample = ProcessSample::read();
        check(sample.cpuSeconds && *sample.cpuSeconds >= 0, "Could not read process CPU time.");
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
        check(sample.ramMiB && *sample.ramMiB > 0, "Could not read resident RAM.");
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
