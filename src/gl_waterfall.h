// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cairo_display.h"

#include <wx/glcanvas.h>
#include <functional>
#include <memory>

class WaterfallCanvas final : public wxGLCanvas {
public:
    using Overlay = std::function<void(cairo_t*, CanvasColors)>;
    WaterfallCanvas(wxWindow* parent, const SignalDisplay& display, Overlay overlay);
    void setView(BandmapLayout layout, ReceiverBand band);
    void refreshOverlay();

private:
    struct Tile {
        unsigned texture = 0;
        int x, y, width, height, textureWidth, textureHeight;
    };

    void paint(wxPaintEvent&);
    void uploadHistory();
    void uploadOverlay(wxSize size, CanvasColors colors);

    const SignalDisplay& display_;
    Overlay overlay_;
    BandmapLayout view_;
    ReceiverBand band_ = receiverBand(ReceiverMode::Audio);
    std::unique_ptr<wxGLContext> context_;
    unsigned history_ = 0;
    std::uint64_t uploadedFrames_ = 0, uploadedRevision_ = 0;
    std::vector<Tile> tiles_;
    wxSize overlaySize_;
    CanvasColors overlayColors_;
    bool overlayDirty_ = true;
    bool reportedError_ = false;
};
