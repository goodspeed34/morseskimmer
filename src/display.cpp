// SPDX-License-Identifier: GPL-3.0-or-later
#include "display.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
using namespace Gdiplus;
const Color background(255, 9, 23, 34);
const Color scaleBackground(255, 21, 39, 53);
const Color grid(54, 141, 189, 211);
const Color labels(255, 174, 200, 212);
const Color signal(255, 87, 215, 197);
const Color marker(255, 255, 193, 103);

int axisY(RECT rect, ReceiverBand band, int hz) {
    return rect.bottom - 1 - MulDiv(hz - band.low, rect.bottom - rect.top - 1, band.high - band.low);
}

std::wstring frequencyLabel(int hz, bool signedBand) {
    return (signedBand && hz > 0 ? L"+" : L"") + std::to_wstring(hz);
}

void label(Graphics& graphics, const std::wstring& text, const Font& font,
           const SolidBrush& brush, float x, float y) {
    graphics.DrawString(text.c_str(), static_cast<int>(text.size()), &font, PointF(x, y), &brush);
}

void paintScope(Graphics& graphics, RECT scope, ReceiverBand band, const Receiver::Spectrum& values,
                const Font& font, std::optional<int> selected, bool live) {
    const int width = scope.right - scope.left;
    const int height = scope.bottom - scope.top;
    if (width <= 0 || height < 40) return;
    SolidBrush backdrop(scaleBackground), text(labels);
    graphics.FillRectangle(&backdrop, scope.left, scope.top, width, height);
    const int left = scope.left + 12;
    const int right = scope.right - 20;
    const int top = scope.top + 7;
    const int bottom = scope.bottom - 19;
    const auto xAt = [&](int hz) {
        return left + MulDiv(hz - band.low, right - left, band.high - band.low);
    };
    Pen gridPen(grid), zeroPen(labels), trace(signal, 1.25f), cursor(marker);
    for (int i = 0; i < 4; ++i) {
        const int y = top + MulDiv(i, bottom - top, 3);
        graphics.DrawLine(&gridPen, left, y, right, y);
    }
    for (int hz = band.low < 0 ? band.low : band.tick; hz <= band.high; hz += band.tick) {
        const int x = xAt(hz);
        graphics.DrawLine(hz == 0 ? &zeroPen : &gridPen, x, top, x, bottom + 2);
        const auto value = frequencyLabel(hz, band.low < 0);
        label(graphics, value, font, text, std::clamp<float>(x - value.size() * 3.0f,
              scope.left, scope.right - value.size() * 6.5f), bottom + 3.0f);
    }
    if (!live) return;
    std::array<PointF, Receiver::Spectrum{}.size()> points{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        points[i].X = left + static_cast<float>(i) * (right - left) / (values.size() - 1);
        points[i].Y = bottom - values[i] * (bottom - top);
    }
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.DrawLines(&trace, points.data(), static_cast<int>(points.size()));
    graphics.SetSmoothingMode(SmoothingModeNone);
    if (selected)
        graphics.DrawLine(&cursor, xAt(*selected), top, xAt(*selected), bottom);
}
} // namespace

int frequencyAtY(RECT rect, ReceiverBand band, int y) {
    return band.low + MulDiv(rect.bottom - 1 - y, band.high - band.low, rect.bottom - rect.top - 1);
}

void SignalDisplay::clear() {
    levels_.fill(0);
    pixels_.fill(palette_.front());
}

void SignalDisplay::append(const Receiver::Spectrum& spectrum) {
    for (int y = 0; y < rows; ++y) {
        auto* row = levels_.data() + y * columns;
        auto* colors = pixels_.data() + y * columns;
        std::memmove(row, row + 1, (columns - 1) * sizeof(*row));
        std::memmove(colors, colors + 1, (columns - 1) * sizeof(*colors));
        row[columns - 1] = static_cast<std::uint8_t>(std::lround(spectrum[rows - 1 - y] * 255));
        colors[columns - 1] = palette_[row[columns - 1]];
    }
}

void SignalDisplay::configure(WaterfallSettings appearance) {
    const float brightness = (appearance.brightness - 50) / 180.0f;
    const float contrast = std::exp2((appearance.contrast - 50) / 35.0f);
    const float gamma = std::exp2((50 - appearance.gamma) / 45.0f);
    palette_[0] = background.GetValue();
    for (std::size_t i = 1; i < palette_.size(); ++i) {
        const float raw = static_cast<float>(i) / 255.0f;
        const float level = std::pow(std::clamp((raw - 0.5f) * contrast + 0.5f + brightness,
                                                0.0f, 1.0f), gamma);
        const float heat = level * level * level;
        if (appearance.color)
            palette_[i] = Color(255, 9 + static_cast<BYTE>(236 * heat),
                                23 + static_cast<BYTE>(215 * level),
                                34 + static_cast<BYTE>(151 * std::sqrt(level))).GetValue();
        else
            palette_[i] = Color(255, 9 + static_cast<BYTE>(226 * level),
                                23 + static_cast<BYTE>(219 * level),
                                34 + static_cast<BYTE>(216 * level)).GetValue();
    }
    std::transform(levels_.begin(), levels_.end(), pixels_.begin(),
                   [&](std::uint8_t value) { return palette_[value]; });
}

void SignalDisplay::paint(HDC dc, RECT water, RECT scope, ReceiverBand band,
                          const Receiver::Spectrum& spectrum, bool running, bool blind,
                          std::optional<int> selected) const {
    if (water.right <= water.left || water.bottom - water.top < 2) return;
    Graphics graphics(dc);
    graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    const Font font(L"Segoe UI", 11, FontStyleRegular, UnitPixel);
    const Font hintFont(L"Segoe UI", 15, FontStyleRegular, UnitPixel);
    SolidBrush backdrop(background), rail(scaleBackground), text(labels), selection(marker);
    const int height = water.bottom - water.top;
    const int axisWidth = scope.right - water.right;
    graphics.FillRectangle(&rail, water.right, water.top, axisWidth, height);
    graphics.FillRectangle(&backdrop, water.left, water.top, water.right - water.left, height);
    if (!blind) {
        Bitmap image(columns, rows, columns * sizeof(ARGB), PixelFormat32bppPARGB,
                     reinterpret_cast<BYTE*>(const_cast<ARGB*>(pixels_.data())));
        graphics.SetInterpolationMode(InterpolationModeNearestNeighbor);
        graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
        graphics.DrawImage(&image, Rect(water.left, water.top, water.right - water.left, height));
        graphics.SetPixelOffsetMode(PixelOffsetModeDefault);
    }
    Pen gridPen(grid), selectionPen(marker);
    gridPen.SetDashStyle(DashStyleDot);
    for (int hz = band.low < 0 ? band.low : band.tick; hz <= band.high; hz += band.tick) {
        const int y = axisY(water, band, hz);
        graphics.DrawLine(&gridPen, water.left, y, water.right + 5, y);
        label(graphics, frequencyLabel(hz, band.low < 0), font, text, water.right + 7.0f,
              static_cast<float>(std::clamp<LONG>(y - 7, water.top, water.bottom - 16)));
    }
    if (selected && !blind) {
        const int y = axisY(water, band, *selected);
        graphics.DrawLine(&selectionPen, water.left, y, water.right, y);
        const Point notch[] = {{water.right - 1, y}, {water.right + 6, y - 4}, {water.right + 6, y + 4}};
        graphics.FillPolygon(&selection, notch, 3);
    }
    if (blind || !running) {
        const auto message = blind ? L"Blind mode is on" : L"Start the receiver to view live signals";
        StringFormat center;
        center.SetAlignment(StringAlignmentCenter);
        center.SetLineAlignment(StringAlignmentCenter);
        graphics.DrawString(message, -1, &hintFont,
                            RectF(water.left, water.top, water.right - water.left, height),
                            &center, &text);
    }
    paintScope(graphics, scope, band, spectrum, font, selected, running && !blind);
}
