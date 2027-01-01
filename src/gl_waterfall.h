// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cairo_display.h"

#include <wx/glcanvas.h>
#include <wx/timer.h>
#include <chrono>
#include <functional>
#include <memory>

class WaterfallCanvas final : public wxGLCanvas {
public:
    using Overlay = std::function<void(cairo_t*, CanvasColors)>;
    WaterfallCanvas(wxWindow* parent, SignalDisplay& display, Overlay overlay);
    void setView(BandmapLayout layout, ReceiverBand passband);
    void refreshOverlay();
    void refreshHistory();

private:
    struct Tile {
        unsigned texture = 0;
        int x, y, width, height, textureWidth, textureHeight;
    };

    void paint(wxPaintEvent&);
    void uploadHistory(int height);
    void uploadOverlay(wxSize size, CanvasColors colors);

    SignalDisplay& display_;
    Overlay overlay_;
    BandmapLayout view_;
    ReceiverBand passband_ = receiverBand(ReceiverMode::Audio);
    std::unique_ptr<wxGLContext> context_;
    wxTimer historyTimer_;
    std::chrono::steady_clock::time_point lastPaint_;
    unsigned history_ = 0;
    int historyWidth_ = 0, historyHeight_ = 0, maxTextureSize_ = 0;
    std::uint64_t uploadedFrames_ = 0, uploadedRevision_ = 0;
    std::vector<Tile> tiles_;
    std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> overlaySurface_{nullptr, cairo_surface_destroy};
    wxSize overlaySize_;
    int overlayLeftEnd_ = 0, overlayRightStart_ = 0;
    CanvasColors overlayColors_;
    bool overlayDirty_ = true;
    bool reportedError_ = false;
};
