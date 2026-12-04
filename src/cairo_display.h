// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "receiver.h"
#include <cairo.h>
#include <optional>
#include <string_view>

struct WaterfallSettings {
    int brightness = 50, contrast = 50, gamma = 50;
    bool color = true;
};

struct FrequencyView {
    int top = 26, bottom = 26;
    int bottomHz = 200;
    int hzPerPixel = 8;
    int yAt(int hz) const;
    int hzAt(int y) const;
    void fitToBand(ReceiverBand band, std::optional<int> center = {});
};

struct BandmapLayout {
    int left = 10;
    int waterfallRight = 10;
    int scaleRight = 10;
    int right = 10;
    FrequencyView frequency;
    std::int64_t rfCenterHz = 0;
    int labelLeft() const { return scaleRight + 22; }
    int labelRight() const { return right - 14; }
};

const char* channelStateName(morsedec_state state);

enum class BandmapLabelMode { VerifiedCalls, AllCalls, RawText };

struct BandmapLabelOptions {
    BandmapLabelMode mode = BandmapLabelMode::VerifiedCalls;
    bool showReports = false;
    Receiver::DecodeRange cwSegment{};
    Receiver::DecodeRange cwDecodeSpan{};
    std::optional<int> pinnedHz{};
};

struct BandmapLabelPlacement {
    std::size_t channelIndex;
    int markerY, labelY;
};

std::wstring_view bandmapCaption(const Channel& channel, BandmapLabelMode mode);
std::vector<BandmapLabelPlacement> placeBandmapLabels(BandmapLayout layout, const std::vector<Channel>& channels,
                                                       std::uint64_t selected, BandmapLabelOptions options);

struct WaterfallSpan {
    int x;
    int first;
    int count;
};

struct Rgba {
    std::uint8_t red, green, blue, alpha;
};
static_assert(sizeof(Rgba) == 4);

inline constexpr Rgba waterfallBackground{3, 33, 45, 255};
inline constexpr std::uint32_t decodedCallTextColor = 0x13605b;

struct CanvasColors {
    std::uint32_t background = 0xf8fafa;
    std::uint32_t foreground = 0x19363c;
    std::uint32_t highlight = 0x9c5a17;

    bool operator==(const CanvasColors& other) const {
        return background == other.background && foreground == other.foreground && highlight == other.highlight;
    }
};

class SignalDisplay {
public:
    static constexpr int rows = static_cast<int>(Receiver::Spectrum{}.size());
    static constexpr int columns = 1024;
    void clear();
    void append(const Receiver::Spectrum& spectrum);
    void configure(WaterfallSettings appearance);
    void paintOverlay(cairo_t* cr, BandmapLayout layout, ReceiverBand band, const std::vector<Channel>& channels,
                      std::uint64_t selected, bool running, BandmapLabelOptions options = {},
                      CanvasColors colors = {}) const;
    std::array<WaterfallSpan, 2> historySpans(int left, int right) const;
    const Rgba* pixels() const { return pixels_.data(); }
    int nextColumn() const { return next_; }
    std::uint64_t framesWritten() const { return framesWritten_; }
    std::uint64_t revision() const { return revision_; }

private:
    std::vector<std::uint8_t> levels_ = std::vector<std::uint8_t>(columns * rows);
    std::vector<Rgba> pixels_ = std::vector<Rgba>(columns * rows);
    std::array<Rgba, 256> palette_{};
    int next_ = 0;
    int captured_ = 0;
    std::uint64_t framesWritten_ = 0;
    std::uint64_t revision_ = 0;
};

void paintBandScope(cairo_t* cr, int width, int height, ReceiverBand band,
                    const Receiver::Spectrum& spectrum, std::optional<int> selected, bool live, CanvasColors colors,
                    std::optional<ReceiverBand> viewport = {});
