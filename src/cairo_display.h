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
    static constexpr int initialColumns = 1024;
    int columns() const { return static_cast<int>(history_.size()); }
    void ensureColumns(int width);
    void clear();
    void setRange(WaterfallRange range, std::int64_t centerHz);
    void append(WaterfallBins bins, const std::vector<std::uint8_t>& frames, std::int64_t centerHz = 0);
    void configure(WaterfallSettings appearance);
    // Physical texture rows changed by projection, wrapping at the bottom.
    struct RowUpdate { int first, count; };
    RowUpdate project(FrequencyView view, ReceiverBand passband, int rows, std::int64_t centerHz = 0);
    void paintOverlay(cairo_t* cr, BandmapLayout layout, ReceiverBand band, const std::vector<Channel>& channels,
                      std::uint64_t selected, bool running, BandmapLabelOptions options = {},
                      CanvasColors colors = {}) const;
    std::array<WaterfallSpan, 2> historySpans(int left, int right) const;
    // Each time column is contiguous, including in the OpenGL texture.
    const Rgba* pixels(int column = 0) const {
        return projection_ ? pixels_.data() + static_cast<std::size_t>(column) * projection_->rows : nullptr;
    }
    int topRow() const { return topRow_; }
    int nextColumn() const { return next_; }
    std::uint64_t framesWritten() const { return framesWritten_; }
    std::uint64_t revision() const { return revision_; }

private:
    struct Projection {
        double topEdgeHz, spanHz;
        ReceiverBand passband;
        int rows;
        std::int64_t centerHz;
    };
    struct RowSample {
        int first, last;
        double fraction = 0;
    };
    struct Column {
        std::vector<std::uint8_t> levels;
        WaterfallBins bins;
        std::int64_t centerHz = 0;
    };
    void updateRowSamples(const Column& column, int begin, int end);
    void projectColumn(int column, int beginRow, int endRow);

    std::vector<Column> history_{initialColumns};
    std::optional<WaterfallRange> retainedRange_;
    bool absoluteRange_ = false;
    std::vector<std::uint8_t> intensities_;
    std::vector<Rgba> pixels_;
    int topRow_ = 0;
    std::optional<Projection> projection_;
    std::vector<RowSample> rowSamples_;
    WaterfallBins rowBins_;
    std::int64_t rowCenterHz_ = 0;
    std::array<Rgba, 256> palette_{};
    int next_ = 0;
    int captured_ = 0;
    std::uint64_t framesWritten_ = 0;
    std::uint64_t revision_ = 0;
};

std::optional<int> bandScopeFrequencyAt(int width, int height, int x, int y, ReceiverBand band,
                                       std::optional<ReceiverBand> viewport = {});
std::uint64_t bandScopeChannelAt(int width, int height, int x, int y, ReceiverBand band,
                                 const std::vector<Channel>& channels, std::optional<ReceiverBand> viewport = {});
void paintBandScope(cairo_t* cr, int width, int height, ReceiverBand band,
                    const Receiver::Spectrum& spectrum, std::optional<int> selected, bool live, CanvasColors colors,
                    std::optional<ReceiverBand> viewport = {}, std::int64_t rfOrigin = 0, int rfDirection = 1);
