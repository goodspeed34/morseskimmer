// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "receiver.h"

#include <objidl.h>
#include <gdiplus.h>
#include <optional>

struct WaterfallSettings {
    int brightness = 50;
    int contrast = 50;
    int gamma = 50;
    bool color = true;
};

class SignalDisplay {
public:
    void clear();
    void append(const Receiver::Spectrum& spectrum);
    void configure(WaterfallSettings appearance);
    void paint(HDC dc, RECT waterfall, RECT scope, ReceiverBand band,
               const Receiver::Spectrum& spectrum, bool running, bool blind,
               std::optional<int> selected) const;

private:
    static constexpr int rows = static_cast<int>(Receiver::Spectrum{}.size());
    static constexpr int columns = 384;
    std::array<std::uint8_t, columns * rows> levels_{};
    std::array<Gdiplus::ARGB, columns * rows> pixels_{};
    std::array<Gdiplus::ARGB, 256> palette_{};
};

int frequencyAtY(RECT waterfall, ReceiverBand band, int y);
