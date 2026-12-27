// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>

struct ProcessSample {
    std::chrono::steady_clock::time_point time;
    std::optional<double> cpuSeconds, ramMiB;
    static ProcessSample read();
};

template<typename T>
struct PeakStat {
    T current{}, peak{};

    void update(T value) {
        current = value;
        if (value > peak) peak = value;
    }
};

// Count cluster events once at the server, independent of the number of
// subscribers. The rolling minute is separate from both DX caches.
class DxClusterStats {
    using Clock = std::chrono::steady_clock;

public:
    enum Event { Published, Cq, Duplicate, NonCq, MissingInfo, HistoryRequest, EventCount };
    struct Counts {
        std::size_t minute = 0, session = 0;
    };

    void record(Event event, Clock::time_point now);
    void expire(Clock::time_point now);
    const Counts& counts(Event event) const { return counts_[event]; }

    PeakStat<std::size_t> users, subscribers, spotsPerMinute;
    int port = 0;
    bool cqOnly = false;
    std::size_t historySize = 0, cacheSize = 0;
    static constexpr std::size_t historyLimit = 50;
    std::string lastCall, lastUtc;
    std::int64_t lastHz = 0;

private:
    struct Entry {
        Clock::time_point time;
        Event event;
    };
    std::deque<Entry> recent_;
    std::array<Counts, EventCount> counts_{};
};

struct SignalRange {
    std::optional<int> minimum, maximum;

    void observe(int value) {
        if (!minimum || value < *minimum) minimum = value;
        if (!maximum || value > *maximum) maximum = value;
    }
};

// One snapshot of validated, normalized calls across all decoder channels.
// A call seen on multiple channels counts as CQ if any copy is marked CQ.
class SpectrumCalls {
public:
    void add(const std::string& call, bool cq) { calls_[call] |= cq; }
    std::size_t total() const { return calls_.size(); }
    std::size_t cqStations() const {
        return std::count_if(calls_.begin(), calls_.end(), [](const auto& call) { return call.second; });
    }

private:
    std::unordered_map<std::string, bool> calls_;
};

struct SessionStats {
    explicit SessionStats(ProcessSample first = ProcessSample::read());
    void sampleProcess(ProcessSample next, unsigned processors);
    void observeSignal(std::optional<int> snrDb, int wpm);
    void updateSpectrum(std::size_t count, const SpectrumCalls& calls);

    PeakStat<std::optional<double>> cpuPercent, ramMiB;
    PeakStat<std::size_t> decoders, cqStations, callsigns;
    SignalRange snr, speed;
    std::chrono::steady_clock::time_point started;

private:
    ProcessSample previous_;
};
