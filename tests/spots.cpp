// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/spot_filter.h"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Change = SeenCall::Change;
constexpr std::chrono::steady_clock::time_point start{};
constexpr std::int64_t hz = 14025000;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void busyBand() {
    RecentDxSpots spots;
    std::vector<SeenCall> channels(128);
    for (unsigned pass = 0; pass < 3; ++pass) {
        int sent = 0;
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const auto call = "K" + std::to_string(i) + "DX";
            // Initial decode, same snapshot, then a real repeat on every channel.
            if (channels[i].observe(pass == 2 ? 10 : 0, true) != Change::None &&
                spots.accept(call, hz, true, start + pass * 1s)) ++sent;
        }
        check(sent == (pass == 0 ? 128 : 0), "A busy band lost new calls or recycled old spots.");
    }
    check(spots.accept("W1AW", hz, true, start + 3s), "An unrelated new call was throttled.");
    check(!spots.accept("K0DX", hz + 100, true, start + 299s), "A duplicate escaped on a second decoder.");
    check(channels[0].observe(10, true) == Change::None, "Old text became a new decode.");
    check(channels[0].observe(11, true) == Change::Decode &&
          spots.accept("K0DX", hz, true, start + 300s), "A fresh re-spot was delayed by suppressed repeats.");
}

void resetSession() {
    RecentDxSpots spots;
    check(spots.accept("W1AW", hz, true, start), "The first spot was lost.");
    check(!spots.accept("W1AW", hz, true, start + 1s), "A duplicate escaped before reset.");
    spots.clear();
    check(spots.accept("W1AW", hz, true, start + 2s), "Reset suppressed the first fresh decode.");
    check(!spots.accept("W1AW", hz, true, start + 3s), "Reset disabled duplicate filtering.");
    check(spots.size(start + 301s) == 1 && spots.size(start + 302s) == 0,
          "The duplicate cache count did not expire during idle time.");
}

void updates() {
    RecentDxSpots spots;
    SeenCall call;
    check(call.observe(5, false) == Change::Decode && spots.accept("W1AW", hz, false, start),
          "The first non-CQ spot was lost.");
    check(call.observe(5, true) == Change::CqUpgrade && spots.accept("W1AW", hz, true, start + 1s),
          "A later CQ classification was lost.");
    check(call.observe(5, false) == Change::None && call.observe(5, true) == Change::None &&
          call.observe(4, true) == Change::None, "A revised snapshot replayed an old call.");
    check(!spots.accept("W1AW", hz, true, start + 2s), "The CQ upgrade was sent twice.");
    check(spots.accept("W1AW", hz + 101, true, start + 3s), "A new frequency was throttled.");
    check(!spots.accept("W1AW", hz, false, start + 4s), "A second frequency erased the first one.");
    check(!spots.accept("W1AW", hz, true, start + 300s), "The CQ upgrade expired too early.");
    check(spots.accept("W1AW", hz, true, start + 301s), "The CQ upgrade never expired.");
}
}

int main() {
    try {
        busyBand();
        resetSession();
        updates();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
