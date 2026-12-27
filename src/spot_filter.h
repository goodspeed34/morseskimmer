// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <optional>
#include <string>

// One per decoder channel and validated call. A snapshot includes old words
// even when only the signal level, speed or estimated frequency has changed.
class SeenCall {
public:
    enum class Change { None, Decode, CqUpgrade };

    Change observe(std::uint64_t ordinal, bool cq) {
        if (!ordinal_ || ordinal > *ordinal_) {
            ordinal_ = ordinal;
            cq_ = cq;
            return Change::Decode;
        }
        // A trailing TEST can establish CQ after the call was already seen.
        if (ordinal == *ordinal_ && cq && !cq_) {
            cq_ = true;
            return Change::CqUpgrade;
        }
        return Change::None;
    }

private:
    std::optional<std::uint64_t> ordinal_;
    bool cq_ = false;
};

// Shared by all decoder channels. Keep the entire suppression interval,
// independent of how many lines clients can request with SH/DX.
class RecentDxSpots {
    using Clock = std::chrono::steady_clock;
    struct Spot {
        std::string call;
        std::int64_t hz;
        bool cq;
        Clock::time_point sent;
    };
    std::deque<Spot> sent_;

    void expire(Clock::time_point now) {
        while (!sent_.empty() && now - sent_.front().sent >= std::chrono::minutes(5))
            sent_.pop_front();
    }

public:
    void clear() { sent_.clear(); }

    std::size_t size(Clock::time_point now) {
        expire(now);
        return sent_.size();
    }

    bool accept(const std::string& call, std::int64_t hz, bool cq, Clock::time_point now) {
        expire(now);
        for (const auto& prior : sent_)
            if (prior.call == call && std::abs(prior.hz - hz) <= 100 && (prior.cq || !cq))
                return false;
        sent_.push_back({call, hz, cq, now});
        return true;
    }
};
