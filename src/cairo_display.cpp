// SPDX-License-Identifier: GPL-3.0-or-later
#include "cairo_display.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#if defined(_WIN32) && CAIRO_HAS_WIN32_FONT
#include <cairo-win32.h>
#include <memory>
#endif

namespace {
constexpr std::uint32_t cwSpanColor = 0x53b88d;
constexpr std::uint32_t cwScrollMarkerColor = 0x9870d6;
constexpr std::uint32_t normalLabelColor = 0x19363c;

void selectWaterfallFont(cairo_t* cr) {
#if defined(_WIN32) && CAIRO_HAS_WIN32_FONT
    // The Cairo toy font API can resolve the generic "monospace" family to a proportional face.
    static const auto face = [] {
        LOGFONTW font{};
        font.lfCharSet = DEFAULT_CHARSET;
        font.lfWeight = FW_NORMAL;
        font.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
        lstrcpynW(font.lfFaceName, L"Courier New", LF_FACESIZE);
        return std::unique_ptr<cairo_font_face_t, decltype(&cairo_font_face_destroy)>(
            cairo_win32_font_face_create_for_logfontw(&font), cairo_font_face_destroy);
    }();
    if (cairo_font_face_status(face.get()) == CAIRO_STATUS_SUCCESS) {
        cairo_set_font_face(cr, face.get());
        return;
    }
#endif
    cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
}

Rgba waterfallColor(float level, bool useColor) {
    const auto blend = [](Rgba low, Rgba high, float weight) {
        const auto channel = [weight](int start, int end) {
            return static_cast<std::uint8_t>(std::lround(start + (end - start) * weight));
        };
        return Rgba{channel(low.red, high.red), channel(low.green, high.green),
                    channel(low.blue, high.blue), 255};
    };
    constexpr Rgba cyanRamp[] = {
        waterfallBackground, {2, 50, 66, 255}, {0, 91, 113, 255},
        {0, 166, 190, 255}, {58, 251, 255, 255},
    };
    constexpr Rgba colorRamp[] = {
        waterfallBackground, {2, 48, 64, 255}, {0, 87, 110, 255},
        {0, 151, 182, 255}, {0, 229, 250, 255}, {0, 246, 155, 255},
        {57, 244, 47, 255}, {232, 247, 23, 255}, {255, 207, 33, 255},
    };
    const auto* ramp = useColor ? colorRamp : cyanRamp;
    const int segments = static_cast<int>((useColor ? std::size(colorRamp) : std::size(cyanRamp)) - 1);
    const float position = level * segments;
    const int segment = std::min(segments - 1, static_cast<int>(position));
    return blend(ramp[segment], ramp[segment + 1], position - segment);
}

void color(cairo_t* cr, std::uint32_t rgb, double alpha = 1) {
    cairo_set_source_rgba(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0,
                          (rgb & 255) / 255.0, alpha);
}

double luminance(std::uint32_t rgb) {
    const auto linear = [](unsigned component) {
        const double value = (component & 255) / 255.0;
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(rgb >> 16) + 0.7152 * linear(rgb >> 8) + 0.0722 * linear(rgb);
}

std::uint32_t readableAccent(std::uint32_t accent, CanvasColors colors, double minimumContrast) {
    const double background = luminance(colors.background) + 0.05;
    const auto hasContrast = [&](std::uint32_t rgb) {
        const double foreground = luminance(rgb) + 0.05;
        return std::max(background, foreground) / std::min(background, foreground) >= minimumContrast;
    };
    if (hasContrast(accent)) return accent;
    const auto blend = [&](int shift) {
        return ((((accent >> shift) & 255) + ((colors.foreground >> shift) & 255)) / 2) << shift;
    };
    const auto blended = blend(16) | blend(8) | blend(0);
    return hasContrast(blended) ? blended : colors.foreground;
}

void fill(cairo_t* cr, int left, int top, int right, int bottom, std::uint32_t rgb) {
    color(cr, rgb);
    cairo_rectangle(cr, left, top, right - left, bottom - top);
    cairo_fill(cr);
}

void paintScrollIndicator(cairo_t* cr, int leftMargin, FrequencyView view, ReceiverBand band,
                          Receiver::DecodeRange cwDecodeSpan, CanvasColors colors) {
    if (leftMargin < 6 || band.high <= band.low) return;
    const int height = view.bottom - view.top;
    const int bandwidth = band.high - band.low;
    const int visibleSpan = view.hzAt(view.top) - view.bottomHz;
    const int scrollRange = std::max(0, bandwidth - visibleSpan);
    const int thumbHeight = scrollRange == 0 ? height :
        std::clamp(static_cast<int>(std::lround(height * (visibleSpan / static_cast<double>(bandwidth)))),
                   std::min(8, height), height);
    const int offset = std::clamp(band.high - view.hzAt(view.top), 0, scrollRange);
    const int thumbTop = view.top + (scrollRange == 0 ? 0 :
        static_cast<int>(std::lround((height - thumbHeight) * (offset / static_cast<double>(scrollRange)))));
    constexpr int trackWidth = 4;
    const int x = (leftMargin - trackWidth) / 2;
    color(cr, colors.foreground, 0.18);
    cairo_rectangle(cr, x, view.top, trackWidth, height);
    cairo_fill(cr);
    color(cr, colors.foreground, 0.7);
    cairo_rectangle(cr, x, thumbTop, trackWidth, thumbHeight);
    cairo_fill(cr);

    const int markerLeft = x + trackWidth + 1;
    if (!cwDecodeSpan || markerLeft >= leftMargin) return;
    const int low = std::max(cwDecodeSpan->first, band.low);
    const int high = std::min(cwDecodeSpan->second, band.high);
    if (low >= high) return;
    const auto trackRow = [&](int hz) {
        return view.top + static_cast<int>(std::lround(height * ((band.high - hz) / static_cast<double>(bandwidth))));
    };
    const int top = std::min(trackRow(high), view.bottom - 1);
    const int bottom = std::max(trackRow(low), top + 1);
    fill(cr, markerLeft, top, std::min(markerLeft + 2, leftMargin), bottom,
         readableAccent(cwScrollMarkerColor, colors, 3));
}

void text(cairo_t* cr, double x, double y, const std::string& value, std::uint32_t rgb) {
    color(cr, rgb);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, value.c_str());
}

std::string frequency(int hz, bool offset) {
    return (offset && hz > 0 ? "+" : "") + std::to_string(hz);
}

std::string radioKHz(std::int64_t hz) {
    const auto magnitude = std::abs(hz);
    auto label = (hz < 0 ? "-" : "") + std::to_string(magnitude / 1000);
    if (const auto remainder = magnitude % 1000) {
        auto fraction = std::to_string(1000 + remainder).substr(1);
        fraction.erase(fraction.find_last_not_of('0') + 1);
        label += "." + fraction;
    }
    return label;
}

int frequencyTick(int minimum) {
    int decade = 1;
    while (decade * 5 < minimum) decade *= 10;
    return minimum <= decade ? decade : minimum <= 2 * decade ? 2 * decade : 5 * decade;
}

std::string decodedUtf8(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (const auto ch : value) {
        const auto latin1 = static_cast<unsigned char>(ch);
        if (latin1 < 128) result.push_back(static_cast<char>(latin1));
        else {
            result.push_back(static_cast<char>(0xc0 | (latin1 >> 6)));
            result.push_back(static_cast<char>(0x80 | (latin1 & 0x3f)));
        }
    }
    return result;
}

std::wstring_view fitCaption(cairo_t* cr, std::wstring_view caption, int width, bool keepTail) {
    if (caption.empty() || width <= 0) return {};
    if (keepTail && caption.size() > 40) caption.remove_prefix(caption.size() - 40);
    const auto fits = [cr, width](const std::string& line) {
        cairo_text_extents_t extents{};
        cairo_text_extents(cr, line.c_str(), &extents);
        return std::max(extents.x_advance, extents.x_bearing + extents.width) <= width;
    };
    if (fits(decodedUtf8(caption))) return caption;

    // Fit the largest visible portion using the font's measured width.
    const auto slice = [caption, keepTail](std::size_t length) {
        return keepTail ? caption.substr(caption.size() - length) : caption.substr(0, length);
    };
    std::size_t low = 0, high = caption.size();
    while (high - low > 1) {
        const auto middle = low + (high - low) / 2;
        if (fits(decodedUtf8(slice(middle)))) low = middle;
        else high = middle;
    }
    return slice(low);
}

void drawDecodedCaption(cairo_t* cr, int x, int y, const Channel& channel, std::size_t length, CanvasColors colors) {
    const std::wstring_view decoded(channel.text);
    std::size_t from = decoded.size() - length;
    cairo_move_to(cr, x, y);
    const auto paint = [&](std::size_t to, std::uint32_t rgb) {
        if (to <= from) return;
        color(cr, rgb);
        cairo_show_text(cr, decodedUtf8(decoded.substr(from, to - from)).c_str());
        from = to;
    };
    for (const auto& span : channel.callsignSpans) {
        paint(span.start, colors.foreground);
        paint(span.start + span.length, readableAccent(decodedCallTextColor, colors, 4.5));
    }
    paint(decoded.size(), colors.foreground);
}

std::uint32_t stateColor(morsedec_state state) {
    switch (state) {
    case MORSEDEC_STATE_PAUSE: return 0x677783;
    case MORSEDEC_STATE_DECODING: return 0x008365;
    case MORSEDEC_STATE_LOCKED_PAUSE: return 0x77549e;
    case MORSEDEC_STATE_LOCKED_DECODING: return 0x2869b1;
    case MORSEDEC_STATE_NONE: return 0x9a6400;
    }
    return 0x677783;
}
}

const char* channelStateName(morsedec_state state) {
    switch (state) {
    case MORSEDEC_STATE_PAUSE: return "Paused";
    case MORSEDEC_STATE_DECODING: return "Decoding";
    case MORSEDEC_STATE_LOCKED_PAUSE: return "Locked · paused";
    case MORSEDEC_STATE_LOCKED_DECODING: return "Locked · decoding";
    case MORSEDEC_STATE_NONE: return "Acquiring";
    }
    return "Unknown";
}

int FrequencyView::yAt(int hz) const {
    return bottom - 1 - static_cast<int>(std::lround(static_cast<double>(hz - bottomHz) / hzPerPixel));
}

int FrequencyView::hzAt(int y) const {
    return bottomHz + (bottom - 1 - y) * hzPerPixel;
}

void FrequencyView::fitToBand(ReceiverBand band, std::optional<int> center) {
    const int span = std::max(0, bottom - top - 1) * hzPerPixel;
    if (center) bottomHz = *center - span / 2;
    bottomHz = std::clamp(bottomHz, band.low, std::max(band.low, band.high - span));
}

std::wstring_view bandmapCaption(const Channel& channel, BandmapLabelMode mode) {
    const auto& decoded = mode == BandmapLabelMode::RawText ? channel.text :
                         (mode == BandmapLabelMode::AllCalls ? channel.allCalls : channel.verifiedCalls);
    return decoded.empty() ? channel.qrl : decoded;
}

std::vector<BandmapLabelPlacement> placeBandmapLabels(BandmapLayout layout, const std::vector<Channel>& channels,
                                                       std::uint64_t selected, BandmapLabelOptions options) {
    constexpr int spacing = 17;
    const auto& view = layout.frequency;
    const int top = view.top + 7;
    const int bottom = view.bottom - 8;
    if (bottom < top || layout.labelLeft() >= layout.labelRight()) return {};

    std::vector<BandmapLabelPlacement> labels;
    for (std::size_t i = 0; i < channels.size(); ++i) {
        const auto& channel = channels[i];
        const int y = view.yAt(channel.hz);
        if (y >= view.top && y < view.bottom &&
            (channel.id == selected || (options.showReports && channel.report) ||
             !bandmapCaption(channel, options.mode).empty()))
            labels.push_back({i, y, y});
    }
    if (labels.empty()) return labels;

    const auto capacity = static_cast<std::size_t>((bottom - top) / spacing + 1);
    if (labels.size() > capacity) {
        const auto priority = [&](const BandmapLabelPlacement& row) {
            const auto& channel = channels[row.channelIndex];
            if (channel.id == selected) return 2;
            return channel.state == MORSEDEC_STATE_DECODING || channel.state == MORSEDEC_STATE_LOCKED_DECODING
                ? 1 : 0;
        };
        std::stable_sort(labels.begin(), labels.end(),
                         [&](const auto& a, const auto& b) { return priority(a) > priority(b); });
        labels.resize(capacity);
    }
    std::stable_sort(labels.begin(), labels.end(),
                     [](const auto& a, const auto& b) { return a.markerY < b.markerY; });

    // Place the selected label first, then give neighbors enough room on either side.
    const auto pinned = std::find_if(labels.begin(), labels.end(), [&](const auto& row) {
        return channels[row.channelIndex].id == selected;
    });
    const int anchor = pinned == labels.end() ? static_cast<int>(labels.size() / 2) :
                                               static_cast<int>(pinned - labels.begin());
    const int last = static_cast<int>(labels.size()) - 1;
    labels[anchor].labelY = std::clamp(labels[anchor].markerY, top + anchor * spacing,
                                      bottom - (last - anchor) * spacing);
    for (int i = anchor - 1; i >= 0; --i)
        labels[i].labelY = std::clamp(labels[i].markerY, top + i * spacing, labels[i + 1].labelY - spacing);
    for (int i = anchor + 1; i <= last; ++i)
        labels[i].labelY = std::clamp(labels[i].markerY, labels[i - 1].labelY + spacing,
                                     bottom - (last - i) * spacing);
    return labels;
}

void SignalDisplay::ensureColumns(int width) {
    if (width <= columns()) return;
    // A full ring starts at next_. Put it in time order before extending it.
    // Keep the larger buffer on restore so maximizing again retains history.
    if (captured_ == columns())
        std::rotate(history_.begin(), history_.begin() + next_, history_.end());
    history_.resize(width);
    next_ = captured_;
    projection_.reset(); // The texture stride changed.
}

void SignalDisplay::clear() {
    std::fill(intensities_.begin(), intensities_.end(), 0);
    std::fill(pixels_.begin(), pixels_.end(), palette_.front());
    next_ = captured_ = 0;
    framesWritten_ = 0;
    ++revision_;
}

void SignalDisplay::setRange(WaterfallRange range, std::int64_t centerHz) {
    range.low += centerHz;
    range.high += centerHz;
    const bool absolute = centerHz != 0;
    if (retainedRange_ && (absoluteRange_ != absolute || range.low >= retainedRange_->high ||
                           range.high <= retainedRange_->low || range.low >= range.high)) clear();
    if (range.low < range.high) retainedRange_ = range;
    else retainedRange_.reset();
    absoluteRange_ = absolute;
}

void SignalDisplay::append(WaterfallBins bins, const std::vector<std::uint8_t>& frames, std::int64_t centerHz) {
    if (bins.count <= 0) return;
    const auto count = static_cast<std::size_t>(bins.count);
    for (std::size_t start = 0; start + count <= frames.size(); start += count) {
        auto& column = history_[next_];
        const auto* first = frames.data() + start;
        if (column.levels.capacity() > (count + 1) * 2)
            column.levels = std::vector<std::uint8_t>(count + 1);
        else
            column.levels.resize(count + 1);
        std::copy_n(first, count, column.levels.data());
        column.levels[count] = 0;
        column.bins = bins;
        column.centerHz = centerHz;
        if (projection_) projectColumn(next_, 0, projection_->rows);
        next_ = (next_ + 1) % columns();
        captured_ = std::min(captured_ + 1, columns());
        ++framesWritten_;
    }
}

SignalDisplay::RowUpdate SignalDisplay::project(FrequencyView view, ReceiverBand passband, int rows,
                                                std::int64_t centerHz) {
    // Align pixel centers to the ruler, including at fractional display scaling.
    const double spanHz = (view.bottom - view.top) * static_cast<double>(view.hzPerPixel);
    const double topEdgeHz = view.hzAt(view.top) + view.hzPerPixel * 0.5;
    int begin = 0, end = rows;
    // Keep overlapping frequencies in the same texture rows. Only an integral
    // shift preserves the FFT sampling positions at the current display scale.
    if (projection_ && projection_->spanHz == spanHz && projection_->rows == rows &&
        projection_->centerHz == centerHz && !(projection_->passband != passband)) {
        const double delta = topEdgeHz - projection_->topEdgeHz;
        if (!delta) return {0, 0};
        const auto shift = std::round(delta * rows / spanHz);
        if (std::abs(shift) < rows && shift * spanHz == delta * rows) {
            const int offset = static_cast<int>(shift);
            topRow_ = (topRow_ + rows - offset) % rows;
            if (offset > 0) end = offset;
            else begin = rows + offset;
        }
    }
    if (end - begin == rows) {
        topRow_ = 0;
        const auto size = static_cast<std::size_t>(columns()) * rows;
        intensities_.resize(size);
        pixels_.resize(size);
        // The captured prefix is about to be overwritten in full.
        const auto empty = static_cast<std::size_t>(captured_) * rows;
        std::fill(intensities_.begin() + empty, intensities_.end(), 0);
        std::fill(pixels_.begin() + empty, pixels_.end(), palette_.front());
    }
    projection_ = Projection{topEdgeHz, spanHz, passband, rows, centerHz};
    ++revision_;
    rowBins_ = {};
    for (int column = 0; column < captured_; ++column) projectColumn(column, begin, end);
    // A live column after a pan needs the entire mapping, not just the exposed edge.
    if (end - begin != rows) rowBins_ = {};
    return {(topRow_ + begin) % rows, end - begin};
}

void SignalDisplay::updateRowSamples(const Column& column, int begin, int end) {
    const auto [topEdgeHz, spanHz, passband, rows, centerHz] = *projection_;
    const double hzPerRow = spanHz / rows;
    rowBins_ = column.bins;
    rowCenterHz_ = column.centerHz;
    // Cache offsets into columns with the same captured span. The extra
    // zero at the end supplies a missing neighbor at an interpolated edge.
    const int count = rowBins_.count;
    const auto index = [count](std::int64_t bin) { return bin >= 0 && bin < count ? static_cast<int>(bin) : count; };
    rowSamples_.resize(rows);
    const double binsPerRow = hzPerRow / rowBins_.hzPerBin;
    const auto shift = centerHz - rowCenterHz_;
    const auto binAt = [&](double hz) { return (hz + shift) / rowBins_.hzPerBin; };
    for (int row = begin; row < end; ++row) {
        rowSamples_[row] = {count, count};
        const double edge = topEdgeHz * rows - row * spanHz;
        const double center = (edge - spanHz * 0.5) / rows;
        const double low = std::max((edge - spanHz) / rows, static_cast<double>(passband.low));
        const double high = std::min(edge / rows, static_cast<double>(passband.high));
        if (low >= high) continue;
        if (binsPerRow >= 1) {
            const auto first = static_cast<std::int64_t>(std::ceil(binAt(low))) - rowBins_.first;
            const auto last = static_cast<std::int64_t>(std::ceil(binAt(high))) - rowBins_.first - 1;
            if (first <= last && first < count && last >= 0)
                rowSamples_[row] = {static_cast<int>(std::max<std::int64_t>(first, 0)),
                                    static_cast<int>(std::min<std::int64_t>(last, count - 1))};
            continue;
        }
        const double bin = binAt(std::clamp(center, low, high));
        const auto first = static_cast<std::int64_t>(std::floor(bin));
        const auto offset = first - rowBins_.first;
        rowSamples_[row] = {index(offset), index(offset + (bin > first)), bin - first};
    }
}

void SignalDisplay::projectColumn(int column, int beginRow, int endRow) {
    const auto& history = history_[column];
    if (rowBins_.hzPerBin != history.bins.hzPerBin || rowCenterHz_ != history.centerHz ||
        rowBins_.first != history.bins.first || rowBins_.count != history.bins.count)
        updateRowSamples(history, beginRow, endRow);
    const auto* levels = history.levels.data();
    const auto offset = static_cast<std::size_t>(column) * projection_->rows;
    auto* intensity = intensities_.data() + offset;
    auto* pixels = pixels_.data() + offset;
    int textureRow = topRow_ + beginRow;
    if (textureRow >= projection_->rows) textureRow -= projection_->rows;
    for (int row = beginRow; row < endRow; ++row) {
        const auto [first, last, fraction] = rowSamples_[row];
        int level = levels[first];
        if (fraction > 0)
            level = static_cast<int>(level + fraction * (levels[last] - level) + 0.5);
        else if (last > first)
            level = *std::max_element(levels + first, levels + last + 1);
        intensity[textureRow] = static_cast<std::uint8_t>(level);
        pixels[textureRow] = palette_[level];
        if (++textureRow == projection_->rows) textureRow = 0;
    }
}

void SignalDisplay::configure(WaterfallSettings appearance) {
    const float brightness = (appearance.brightness - 50) / 180.0f;
    const float contrast = std::exp2((appearance.contrast - 50) / 35.0f);
    const float gamma = std::exp2((50 - appearance.gamma) / 45.0f);
    palette_[0] = waterfallBackground;
    for (std::size_t i = 1; i < palette_.size(); ++i) {
        const float raw = static_cast<float>(i) / 255.0f;
        const float level = std::pow(std::clamp((raw - 0.5f) * contrast + 0.5f + brightness,
                                                0.0f, 1.0f), gamma);
        palette_[i] = waterfallColor(level, appearance.color);
    }
    // Palette edits leave the FFT sampling and circular row offset intact.
    if (projection_) {
        std::transform(intensities_.begin(), intensities_.end(), pixels_.begin(),
                       [this](std::uint8_t level) { return palette_[level]; });
        ++revision_;
    }
}

std::array<WaterfallSpan, 2> SignalDisplay::historySpans(int left, int right) const {
    const int visible = std::clamp(right - left, 0, captured_);
    const int recent = std::min(visible, next_);
    const int wrapped = visible - recent;
    return {{{right - visible, columns() - wrapped, wrapped},
             {right - recent, next_ - recent, recent}}};
}

void SignalDisplay::paintOverlay(cairo_t* cr, BandmapLayout layout, ReceiverBand band,
                          const std::vector<Channel>& channels, std::uint64_t selected, bool running,
                          BandmapLabelOptions options, CanvasColors colors) const {
    const auto view = layout.frequency;
    const int width = layout.waterfallRight - layout.left;
    if (layout.right <= layout.waterfallRight || view.bottom <= view.top) return;
    paintScrollIndicator(cr, layout.left, view, band, options.cwDecodeSpan, colors);
    fill(cr, layout.waterfallRight, view.top, layout.right, view.bottom, colors.background);
    selectWaterfallFont(cr);
    cairo_set_font_size(cr, 11);
    cairo_set_line_width(cr, 1);
    const int majorTick = frequencyTick(view.hzPerPixel * 40);
    const int minorTick = majorTick / 5;
    const auto low = layout.rfCenterHz + std::max(band.low, view.hzAt(view.bottom - 1));
    const auto high = layout.rfCenterHz + std::min(band.high, view.hzAt(view.top));
    int lastLabel = view.top - 15;
    for (auto tick = high - (high % minorTick + minorTick) % minorTick; tick >= low; tick -= minorTick) {
        const int hz = static_cast<int>(tick - layout.rfCenterHz);
        const int y = view.yAt(hz);
        const bool major = tick % majorTick == 0;
        color(cr, colors.foreground, major ? 0.6 : 0.35);
        cairo_move_to(cr, layout.waterfallRight, y + 0.5);
        cairo_line_to(cr, layout.waterfallRight + (major ? 7 : 4), y + 0.5);
        cairo_stroke(cr);
        const int baseline = std::clamp(y + 4, view.top + 9, std::max(view.top + 9, view.bottom - 3));
        if (major && baseline - lastLabel >= 15) {
            const auto label = layout.rfCenterHz ? radioKHz(tick)
                                                 : frequency(hz, band.low < 0);
            text(cr, layout.waterfallRight + 10, baseline, label, colors.foreground);
            lastLabel = baseline;
        }
    }
    if (options.cwSegment) {
        const int top = std::max(view.top, view.yAt(options.cwSegment->second));
        const int bottom = std::min(view.bottom, view.yAt(options.cwSegment->first) + 1);
        if (top < bottom)
            fill(cr, layout.scaleRight - 3, top, layout.scaleRight, bottom, readableAccent(cwSpanColor, colors, 3));
    }

    const auto chosen = std::find_if(channels.begin(), channels.end(),
                                    [selected](const Channel& channel) { return channel.id == selected; });
    if (options.pinnedHz || chosen != channels.end()) {
        const int y = view.yAt(options.pinnedHz ? *options.pinnedHz : chosen->hz);
        if (y >= view.top && y < view.bottom) {
            color(cr, readableAccent(colors.highlight, colors, 3));
            cairo_move_to(cr, layout.waterfallRight, y + 0.5);
            cairo_line_to(cr, layout.scaleRight, y + 0.5);
            cairo_stroke(cr);
        }
    }
    if (layout.right > layout.scaleRight) {
        const int textRight = layout.labelRight();
        const int markerX = layout.scaleRight + 12;
        const auto labels = placeBandmapLabels(layout, channels, selected, options);
        cairo_save(cr);
        cairo_rectangle(cr, layout.scaleRight, view.top, std::max(0, textRight - layout.scaleRight),
                        view.bottom - view.top);
        cairo_clip(cr);
        for (const auto& row : labels) {
            if (row.markerY == row.labelY) continue;
            color(cr, colors.foreground, 0.5);
            cairo_move_to(cr, markerX + 4, row.markerY + 0.5);
            cairo_line_to(cr, layout.labelLeft() - 4, row.labelY + 0.5);
            cairo_line_to(cr, layout.labelLeft() - 2, row.labelY + 0.5);
            cairo_stroke(cr);
        }
        for (const auto& channel : channels) {
            const int y = view.yAt(channel.hz);
            if (y < view.top || y >= view.bottom) continue;
            color(cr, readableAccent(stateColor(channel.state), colors, 3));
            cairo_arc(cr, markerX, y, 4, 0, 6.28318530718);
            cairo_fill(cr);
            if (channel.id == selected) {
                color(cr, readableAccent(colors.highlight, colors, 3));
                cairo_arc(cr, markerX, y, 6, 0, 6.28318530718);
                cairo_stroke(cr);
            }
        }
        for (const auto& row : labels) {
            const auto& channel = channels[row.channelIndex];
            const int y = row.labelY;
            const bool raw = options.mode == BandmapLabelMode::RawText;
            const bool report = options.showReports && channel.report;
            const auto caption = bandmapCaption(channel, options.mode);
            int textX = layout.labelLeft();
            if (report) {
                fill(cr, textX, y - 7, textX + 25, y + 7, 0xf3dbe8);
                text(cr, textX + 2, y + 4, "599", 0x733b61);
                textX += 30;
            }
            const auto labelColor = options.mode == BandmapLabelMode::VerifiedCalls && channel.labelColor != normalLabelColor
                ? readableAccent(channel.labelColor, colors, 4.5) : colors.foreground;
            const int textWidth = textRight - textX;
            if (caption.empty() && channel.id == selected && !report) {
                const auto fallback = std::to_wstring(channel.hz) + L" Hz";
                text(cr, textX, y + 4, decodedUtf8(fitCaption(cr, fallback, textWidth, false)), labelColor);
            } else if (const auto line = fitCaption(cr, caption, textWidth, raw); !line.empty()) {
                if (raw && !channel.text.empty()) drawDecodedCaption(cr, textX, y + 4, channel, line.size(), colors);
                else text(cr, textX, y + 4, decodedUtf8(line), labelColor);
            }
        }
        cairo_restore(cr);
    }
    if (width > 0 && !running && !captured_) {
        cairo_save(cr);
        cairo_set_font_size(cr, 22);
        cairo_new_path(cr);
        cairo_move_to(cr, 0, 0);
        // Size the prompt using the actual glyph outlines instead of bitmap metrics.
        cairo_text_path(cr, "START THE RECEIVER TO VIEW LIVE SIGNALS");
        double left, top, right, bottom;
        cairo_path_extents(cr, &left, &top, &right, &bottom);
        const std::unique_ptr<cairo_path_t, decltype(&cairo_path_destroy)> path(cairo_copy_path(cr), cairo_path_destroy);
        cairo_new_path(cr);
        if (right > left && bottom > top) {
            const double scale = std::min({1.0, std::max(1, width - 24) / (right - left),
                                           std::max(1, view.bottom - view.top - 4) / (bottom - top)});
            cairo_translate(cr, layout.left + width / 2.0, (view.top + view.bottom) / 2.0);
            cairo_scale(cr, scale, scale);
            cairo_translate(cr, -(left + right) / 2, -(top + bottom) / 2);
            cairo_append_path(cr, path.get());
            color(cr, 0xaec8d4);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }
}

namespace {
struct ScopePlot {
    int left, top, right, bottom, low, high;

    bool contains(int x, int y) const {
        return x >= left && x <= right && y >= top && y <= bottom;
    }

    double xAt(double hz) const {
        return left + (hz - low) * (right - left) / (high - low);
    }
};

std::optional<ScopePlot> scopePlot(int width, int height, ReceiverBand band, std::optional<ReceiverBand> viewport) {
    const int low = viewport ? std::max(band.low, viewport->low) : band.low;
    const int high = viewport ? std::min(band.high, viewport->high) : band.high;
    if (width < 45 || height < 40 || high <= low) return {};
    return ScopePlot{14, 8, width - 24, height - 24, low, high};
}
}

std::optional<int> bandScopeFrequencyAt(int width, int height, int x, int y, ReceiverBand band,
                                       std::optional<ReceiverBand> viewport) {
    const auto plot = scopePlot(width, height, band, viewport);
    if (!plot || !plot->contains(x, y)) return {};
    const double fraction = static_cast<double>(x - plot->left) / (plot->right - plot->left);
    const int hz = plot->low + static_cast<int>(std::lround(fraction * (plot->high - plot->low)));
    return std::min(hz, band.high - 1);
}

std::uint64_t bandScopeChannelAt(int width, int height, int x, int y, ReceiverBand band,
                                 const std::vector<Channel>& channels, std::optional<ReceiverBand> viewport) {
    const auto plot = scopePlot(width, height, band, viewport);
    if (!plot || !plot->contains(x, y)) return 0;
    int distance = 9;
    std::uint64_t chosen = 0;
    for (const auto& channel : channels) {
        if (channel.hz < plot->low || channel.hz > plot->high || channel.hz >= band.high) continue;
        const auto delta = std::abs(static_cast<int>(std::lround(plot->xAt(channel.hz))) - x);
        if (delta >= distance) continue;
        chosen = channel.id;
        distance = delta;
    }
    return chosen;
}

void paintBandScope(cairo_t* cr, int width, int height, ReceiverBand band,
                    const Receiver::Spectrum& spectrum, std::optional<int> selected, bool live, CanvasColors colors,
                    std::optional<ReceiverBand> viewport, std::int64_t rfOrigin, int rfDirection) {
    const auto plot = scopePlot(width, height, band, viewport);
    if (!plot) return;
    const auto [left, top, right, bottom, low, high] = *plot;
    cairo_set_font_size(cr, 11);
    cairo_set_line_width(cr, 1);
    color(cr, colors.foreground, 0.25);
    for (int i = 0; i <= 4; ++i) {
        const auto y = top + i * (bottom - top) / 4 + .5;
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, right, y);
    }
    cairo_stroke(cr);
    const int tick = viewport || rfOrigin
        ? frequencyTick((high - low) / std::max(1, (right - left) / 80)) : band.tick;
    const auto axisLow = rfDirection * rfOrigin + low;
    const int firstTick = viewport || rfOrigin ? low + static_cast<int>((tick - axisLow % tick) % tick)
                                                : band.low < 0 ? band.low - band.low % tick : tick;
    double lastLabelRight = 0;
    for (int hz = firstTick; hz <= high; hz += tick) {
        const auto x = plot->xAt(hz);
        color(cr, colors.foreground, 0.25);
        cairo_move_to(cr, x + .5, top);
        cairo_line_to(cr, x + .5, bottom);
        cairo_stroke(cr);
        const auto label = rfOrigin ? radioKHz(rfOrigin + rfDirection * hz) + " kHz"
                                    : frequency(hz, band.low < 0);
        cairo_text_extents_t extents{};
        cairo_text_extents(cr, label.c_str(), &extents);
        const auto labelWidth = extents.x_advance;
        const auto labelLeft = std::clamp(x - labelWidth / 2, 4.0, std::max(4.0, width - labelWidth - 4));
        if (labelLeft >= lastLabelRight + 4) {
            text(cr, labelLeft, bottom + 16, label, colors.foreground);
            lastLabelRight = labelLeft + labelWidth;
        }
    }
    if (live) {
        cairo_save(cr);
        cairo_rectangle(cr, left, top, right - left, bottom - top + 1);
        cairo_clip(cr);
        color(cr, colors.foreground);
        const double hzPerBin = static_cast<double>(band.high - band.low) / (spectrum.size() - 1);
        const auto firstBin = static_cast<std::size_t>(std::floor((low - band.low) / hzPerBin));
        const auto lastBin = std::min(spectrum.size() - 1,
                                     static_cast<std::size_t>(std::ceil((high - band.low) / hzPerBin)));
        for (auto i = firstBin; i <= lastBin; ++i) {
            const double x = plot->xAt(band.low + i * hzPerBin);
            const double y = bottom - spectrum[i] * (bottom - top);
            if (i == firstBin) cairo_move_to(cr, x, y);
            else cairo_line_to(cr, x, y);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
    }
    if (selected && *selected >= low && *selected <= high) {
        color(cr, readableAccent(colors.highlight, colors, 3));
        const auto x = plot->xAt(*selected);
        cairo_move_to(cr, x + .5, top);
        cairo_line_to(cr, x + .5, bottom);
        cairo_stroke(cr);
    }
}
