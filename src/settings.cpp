// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
bool letter(char c) { return c >= 'A' && c <= 'Z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
}

std::string normalizeCall(std::string value) {
    const auto first = value.find_first_not_of(" \r\n\t");
    if (first == std::string::npos) return {};
    value = value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
    for (auto& c : value) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    return value;
}

bool plausibleCall(const std::string& value) {
    if (value.size() < 3 || value.size() > 19 || value.front() == '/' || value.back() == '/')
        return false;
    if (!std::all_of(value.begin(), value.end(), [](char c) { return letter(c) || digit(c) || c == '/'; }))
        return false;
    for (std::size_t first = 0; first < value.size();) {
        const auto slash = value.find('/', first);
        const auto last = slash == std::string::npos ? value.size() : slash;
        const auto start = value.begin() + first;
        const auto end = value.begin() + last;
        const auto number = std::find_if(start, end, digit);
        if (last - first >= 3 && number != end && letter(value[last - 1]) &&
            std::count_if(start, end, letter) >= 2) return true;
        if (slash == std::string::npos) break;
        first = slash + 1;
    }
    return false;
}

CallsDatabase loadMasterCalls(const std::filesystem::path& file) {
    if (file.empty()) return {};
    std::ifstream input(file, std::ios::binary);
    if (!input) throw std::runtime_error("The selected callsign database could not be opened.");
    if (std::filesystem::file_size(file) > 16 * 1024 * 1024)
        throw std::runtime_error("The callsign database is larger than 16 MB.");
    const bool binary = file.extension() == L".dta" || file.extension() == L".DTA";
    if (binary) {
        // Super Check Partial DTA format stores NUL-delimited calls after the bucket table.
        input.seekg(5480);
    }
    CallsDatabase calls;
    for (std::string word; std::getline(input, word, binary ? '\0' : '\n');) {
        word = normalizeCall(std::move(word));
        if (plausibleCall(word)) calls.insert(std::move(word));
    }
    if (calls.empty()) throw std::runtime_error("The selected database contains no readable callsigns.");
    return calls;
}

bool acceptsCall(ValidationLevel level, const std::string& call, int copies, const CallsDatabase& database) {
    if (copies < 1 || !plausibleCall(call)) return false;
    const bool known = database.count(call) != 0;
    switch (level) {
    case ValidationLevel::Minimal: return true;
    case ValidationLevel::Normal: return known || copies >= 2;
    case ValidationLevel::Aggressive: return known || copies >= 3;
    case ValidationLevel::Paranoid: return known && copies >= 2;
    }
    return false;
}

int decoderLimit(MiscSettings settings) {
    const int maximum = std::max(settings.maxDecoders, 1);
    if (!settings.adaptive) return maximum;
    const auto cores = std::max(1u, std::thread::hardware_concurrency());
    constexpr auto maxInt = std::numeric_limits<int>::max();
    const int adaptiveMaximum = cores > static_cast<unsigned>(maxInt) / 8u
                                    ? maxInt : static_cast<int>(cores * 8u);
    return std::min(maximum, adaptiveMaximum);
}

ReceiverBand filterBand(const AppSettings& settings) {
    return filterBand(settings, receiverBand(settings.mode, settings.sampleRate));
}

ReceiverBand filterBand(const AppSettings& settings, ReceiverBand band) {
    if (isAudioMode(settings.mode) && settings.filterBandwidth > 0) {
        const int half = settings.filterBandwidth / 2;
        const int start = settings.pitch == 0 ? band.low : settings.pitch - half;
        band.low = std::max(band.low, start);
        band.high = std::min(band.high, start + settings.filterBandwidth);
    }
    return band;
}

std::optional<std::pair<int, int>> cwDecodeRange(ReceiverBand coverage, std::int64_t rfOrigin,
                                               int direction, MiscSettings settings) {
    // Without a known RF frequency the band plan cannot be located, so decode the
    // whole coverage rather than nothing.
    if (!settings.cwOnly || !rfOrigin) return {{coverage.low, coverage.high}};

    struct Segment {
        double low[3], high[3];
    };
    // Primary CW receive segments, in kHz, for IARU Regions 1, 2 and 3.
    constexpr Segment cw[] = {
        {{1810, 1810, 1800}, {1838, 1839, 1830}},
        {{3500, 3500, 3500}, {3570, 3570, 3535}},
        {{5351.5, 5351.5, 5351.5}, {5354, 5354, 5354}},
        {{7000, 7000, 7000}, {7040, 7040, 7030}},
        {{10100, 10100, 10110}, {10130, 10130, 10130}},
        {{14000, 14000, 14000}, {14070, 14070, 14070}},
        {{18068, 18068, 18068}, {18095, 18095, 18095}},
        {{21000, 21000, 21000}, {21070, 21070, 21070}},
        {{24890, 24890, 24890}, {24915, 24915, 24915}},
        {{28000, 28000, 28000}, {28070, 28070, 28070}},
    };
    const auto region = std::clamp(settings.region, 1, 3) - 1;
    for (const auto& segment : cw) {
        const auto a = (static_cast<std::int64_t>(segment.low[region] * 1000) - rfOrigin) * direction;
        const auto b = (static_cast<std::int64_t>(segment.high[region] * 1000) - rfOrigin) * direction;
        const auto low = std::max<std::int64_t>(coverage.low, std::min(a, b));
        const auto high = std::min<std::int64_t>(coverage.high, std::max(a, b));
        if (high - low >= 200) return {{static_cast<int>(low), static_cast<int>(high)}};
    }
    return std::nullopt;
}
