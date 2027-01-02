// SPDX-License-Identifier: GPL-3.0-or-later
#include "gl_waterfall.h"
#include "wx_canvas_colors.h"

#include <wx/dcclient.h>
#include <wx/log.h>

#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#else
#include <GL/gl.h>
#endif

#include <algorithm>
#include <cmath>

namespace {
constexpr int attributes[] = {WX_GL_RGBA, WX_GL_DOUBLEBUFFER, WX_GL_MIN_RED, 8,
                              WX_GL_MIN_GREEN, 8, WX_GL_MIN_BLUE, 8, 0};

void initializeTexture() {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

void quad(int x, int y, int width, int height, double s0 = 0, double s1 = 1, double t0 = 0, double t1 = 1,
          bool transpose = false) {
    const auto texCoord = [transpose](double s, double t) {
        if (transpose) glTexCoord2d(t, s);
        else glTexCoord2d(s, t);
    };
    glBegin(GL_QUADS);
    texCoord(s0, t0); glVertex2i(x, y);
    texCoord(s1, t0); glVertex2i(x + width, y);
    texCoord(s1, t1); glVertex2i(x + width, y + height);
    texCoord(s0, t1); glVertex2i(x, y + height);
    glEnd();
}

int powerOfTwo(int value) {
    int result = 1;
    while (result < value) result *= 2;
    return result;
}
}

WaterfallCanvas::WaterfallCanvas(wxWindow* parent, SignalDisplay& display, Overlay overlay)
    : wxGLCanvas(parent, wxID_ANY, attributes), display_(display), overlay_(std::move(overlay)),
      context_(std::make_unique<wxGLContext>(this)), historyTimer_(this) {
    Bind(wxEVT_PAINT, &WaterfallCanvas::paint, this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Refresh(false); }, historyTimer_.GetId());
}

void WaterfallCanvas::setView(BandmapLayout layout, ReceiverBand passband) {
    view_ = layout;
    passband_ = passband;
    refreshOverlay();
}

void WaterfallCanvas::refreshOverlay() {
    overlayDirty_ = true;
    Refresh(false);
}

void WaterfallCanvas::refreshHistory() {
    if (!IsShownOnScreen() || historyTimer_.IsRunning()) return;
    using namespace std::chrono;
    constexpr auto paintInterval = milliseconds(33);
    const auto delay = ceil<milliseconds>(lastPaint_ + paintInterval - steady_clock::now());
    if (delay <= milliseconds::zero()) Refresh(false);
    else historyTimer_.StartOnce(static_cast<int>(delay.count()));
}

void WaterfallCanvas::uploadHistory(int height) {
    // Time advances one logical pixel per frame. Grow in chunks during a drag.
    const int visible = view_.waterfallRight - view_.left;
    display_.ensureColumns(std::min(maxTextureSize_, (visible + 255) / 256 * 256));
    const int width = display_.columns();
    const bool stale = uploadedRevision_ != display_.revision();
    const auto rows = display_.project(view_.frequency, passband_, height, view_.rfCenterHz);
    if (!history_) {
        glGenTextures(1, &history_);
        glBindTexture(GL_TEXTURE_2D, history_);
        initializeTexture();
        // Frequency runs along S and time along T. Each live column is a
        // contiguous texture row, independent of the width of the window.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    }
    if (historyWidth_ != width || historyHeight_ != height) {
        glBindTexture(GL_TEXTURE_2D, history_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, height, width, 0, GL_RGBA, GL_UNSIGNED_BYTE, display_.pixels());
        historyWidth_ = width;
        historyHeight_ = height;
    } else if (stale || rows.count == height) {
        glBindTexture(GL_TEXTURE_2D, history_);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, height, width, GL_RGBA, GL_UNSIGNED_BYTE, display_.pixels());
    } else {
        const int written = static_cast<int>(std::min<std::uint64_t>(display_.framesWritten() - uploadedFrames_, width));
        if (!written && !rows.count) return;
        glBindTexture(GL_TEXTURE_2D, history_);
        // A pan and new live columns can arrive in the same paint.
        if (rows.count) {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, height);
            const int tail = std::min(rows.count, height - rows.first);
            glTexSubImage2D(GL_TEXTURE_2D, 0, rows.first, 0, tail, width, GL_RGBA, GL_UNSIGNED_BYTE,
                            display_.pixels() + rows.first);
            if (tail < rows.count)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, rows.count - tail, width, GL_RGBA, GL_UNSIGNED_BYTE,
                                display_.pixels());
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
        const int recent = std::min(written, display_.nextColumn());
        const int wrapped = written - recent;
        if (wrapped)
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, width - wrapped, height, wrapped,
                            GL_RGBA, GL_UNSIGNED_BYTE, display_.pixels(width - wrapped));
        if (recent)
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, display_.nextColumn() - recent, height, recent,
                            GL_RGBA, GL_UNSIGNED_BYTE, display_.pixels(display_.nextColumn() - recent));
    }
    uploadedFrames_ = display_.framesWritten();
    uploadedRevision_ = display_.revision();
}

void WaterfallCanvas::uploadOverlay(wxSize size, CanvasColors colors) {
    // Only the start prompt covers the history. Once data arrives the overlay
    // consists of the scroll indicator on the left and ruler/bandmap on the right.
    const int leftEnd = display_.framesWritten() ? std::clamp(view_.left, 0, size.x) : 0;
    const int rightStart = leftEnd ? std::clamp(view_.waterfallRight, leftEnd, size.x) : 0;
    const bool resize = size != overlaySize_ || leftEnd != overlayLeftEnd_ || rightStart != overlayRightStart_;
    if (!overlayDirty_ && !resize && colors == overlayColors_) return;
    if (resize) {
        if (size != overlaySize_) {
            auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size.x, size.y);
            if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
                cairo_surface_destroy(surface);
                return;
            }
            overlaySurface_.reset(surface);
        }
        for (const auto& tile : tiles_) glDeleteTextures(1, &tile.texture);
        tiles_.clear();
        const int maxSize = maxTextureSize_;
        for (int y = 0; y < size.y; y += maxSize) {
            for (int x = 0; x < size.x;) {
                if (x == leftEnd) x = rightStart;
                if (x == size.x) break;
                const int width = std::min(maxSize, (x < leftEnd ? leftEnd : size.x) - x);
                const int height = std::min(maxSize, size.y - y);
                Tile tile{0, x, y, width, height, powerOfTwo(width), powerOfTwo(height)};
                glGenTextures(1, &tile.texture);
                glBindTexture(GL_TEXTURE_2D, tile.texture);
                initializeTexture();
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tile.textureWidth, tile.textureHeight,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                tiles_.push_back(tile);
                x += width;
            }
        }
        overlaySize_ = size;
        overlayLeftEnd_ = leftEnd;
        overlayRightStart_ = rightStart;
    }

    auto* surface = overlaySurface_.get();
    auto* cr = cairo_create(surface);
    // The previous upload converted these pixels in place. Clear only the
    // visible strips, or the full window when the start prompt is visible.
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    for (const auto& tile : tiles_) cairo_rectangle(cr, tile.x, tile.y, tile.width, tile.height);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    overlay_(cr, colors);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    auto* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface) / sizeof(std::uint32_t);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
    for (const auto& tile : tiles_) {
        for (int y = tile.y; y < tile.y + tile.height; ++y) {
            auto* input = reinterpret_cast<std::uint32_t*>(data) + y * stride;
            auto* rgba = reinterpret_cast<Rgba*>(input);
            for (int x = tile.x; x < tile.x + tile.width; ++x) {
                const auto argb = input[x];
                rgba[x] = {static_cast<std::uint8_t>(argb >> 16), static_cast<std::uint8_t>(argb >> 8),
                           static_cast<std::uint8_t>(argb), static_cast<std::uint8_t>(argb >> 24)};
            }
        }
        glBindTexture(GL_TEXTURE_2D, tile.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tile.width, tile.height, GL_RGBA, GL_UNSIGNED_BYTE,
                        reinterpret_cast<const Rgba*>(data) + tile.y * stride + tile.x);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    cairo_surface_mark_dirty(surface);
    overlayColors_ = colors;
    overlayDirty_ = false;
}

void WaterfallCanvas::paint(wxPaintEvent&) {
    wxPaintDC dc(this);
    historyTimer_.Stop();
    const auto size = GetClientSize();
    if (size.x <= 0 || size.y <= 0 || !IsShownOnScreen()) return;
    if (!context_->IsOK() || !SetCurrent(*context_)) {
        dc.SetBackground(wxBrush(GetBackgroundColour()));
        dc.Clear();
        dc.SetTextForeground(GetForegroundColour());
        dc.DrawText("The OpenGL waterfall could not be initialized.", 10, 10);
        return;
    }
    if (!maxTextureSize_) glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize_);
    if (maxTextureSize_ < SignalDisplay::initialColumns) {
        if (!reportedError_) {
            wxLogWarning("The OpenGL driver cannot provide the texture size needed by the waterfall.");
            reportedError_ = true;
        }
        return;
    }
    lastPaint_ = std::chrono::steady_clock::now();
    const double scale = GetContentScaleFactor();
    const auto physical = [scale](int length) { return static_cast<int>(std::lround(length * scale)); };
    glViewport(0, 0, physical(size.x), physical(size.y));
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, size.x, size.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    const auto colors = canvasColors(*this);
    const auto bg = colors.background;
    glClearColor(((bg >> 16) & 255) / 255.0f, ((bg >> 8) & 255) / 255.0f, (bg & 255) / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    uploadOverlay(size, colors);

    const auto view = view_.frequency;
    if (view.bottom > view.top && view_.waterfallRight > view_.left) {
        const int height = std::min(maxTextureSize_, physical(view.bottom) - physical(view.top));
        uploadHistory(height);
        const double top = static_cast<double>(display_.topRow()) / height;
        const auto spans = display_.historySpans(view_.left, view_.waterfallRight);
        if (spans.front().x > view_.left) {
            glColor4ub(waterfallBackground.red, waterfallBackground.green, waterfallBackground.blue,
                       waterfallBackground.alpha);
            quad(view_.left, view.top, spans.front().x - view_.left, view.bottom - view.top);
        }
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, history_);
        glColor4ub(255, 255, 255, 255);
        for (const auto span : spans) {
            if (!span.count) continue;
            quad(span.x, view.top, span.count, view.bottom - view.top,
                 static_cast<double>(span.first) / historyWidth_,
                 static_cast<double>(span.first + span.count) / historyWidth_, top, top + 1, true);
        }
    }
    glEnable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glColor4ub(255, 255, 255, 255);
    for (const auto& tile : tiles_) {
        glBindTexture(GL_TEXTURE_2D, tile.texture);
        quad(tile.x, tile.y, tile.width, tile.height, 0, static_cast<double>(tile.width) / tile.textureWidth,
             0, static_cast<double>(tile.height) / tile.textureHeight);
    }
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    SwapBuffers();
}
