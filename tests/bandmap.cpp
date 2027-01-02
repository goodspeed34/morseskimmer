// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/cairo_display.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
constexpr int width = 760;
constexpr int height = 520;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Canvas {
    std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> image{
        cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height), cairo_surface_destroy};
    std::unique_ptr<cairo_t, decltype(&cairo_destroy)> painter{cairo_create(image.get()), cairo_destroy};

    std::uint32_t pixel(int x, int y) const {
        cairo_surface_flush(image.get());
        const auto* row = cairo_image_surface_get_data(image.get()) + y * cairo_image_surface_get_stride(image.get());
        return reinterpret_cast<const std::uint32_t*>(row)[x] & 0xffffff;
    }
};

void checkFixedWidth(const Canvas& canvas, const char* message) {
    cairo_text_extents_t narrow{}, wide{};
    cairo_text_extents(canvas.painter.get(), "iiii", &narrow);
    cairo_text_extents(canvas.painter.get(), "WWWW", &wide);
    check(narrow.x_advance > 0 && std::abs(narrow.x_advance - wide.x_advance) < 0.01, message);
}

void verifyCanvasColors(const SignalDisplay& display, ReceiverBand band, BandmapLayout layout) {
    for (const auto colors : {CanvasColors{0x222426, 0xf2f0ee, 0x9acaff},
                              CanvasColors{0xf5f3f1, 0x262424, 0x295482}}) {
        Canvas overlay;
        display.paintOverlay(overlay.painter.get(), layout, band, {}, 0, true, {}, colors);
        const int y = layout.frequency.top + 12;
        check(overlay.pixel(layout.scaleRight - 1, y) == colors.background,
              "The frequency scale ignored the canvas background.");
        check(overlay.pixel(layout.scaleRight + 1, y) == colors.background,
              "The bandmap ignored the canvas background.");

        Canvas scope;
        cairo_set_antialias(scope.painter.get(), CAIRO_ANTIALIAS_NONE);
        Receiver::Spectrum spectrum{};
        spectrum.fill(0.5f);
        paintBandScope(scope.painter.get(), width, height, band, spectrum, std::nullopt, true, colors);
        const int traceY = (8 + height - 24) / 2;
        check(scope.pixel(30, traceY) == colors.foreground || scope.pixel(30, traceY - 1) == colors.foreground,
              "The spectrum trace ignored the canvas foreground.");
    }
}

void verifyFollowedSpectrum() {
    const auto band = receiverBand(ReceiverMode::TciIq, 250000);
    FrequencyView view{0, 201, 0, 10};
    view.fitToBand(band, -75000);
    check(view.yAt(-75000) == 100 && view.bottomHz == -76000,
          "An in-band VFO should center the waterfall at the configured scale.");
    view.fitToBand(band, 24000);
    check(view.yAt(24000) == 100 && view.bottomHz == 23000,
          "Moving the VFO should move the visible span.");
    view.fitToBand(band, band.high - 100);
    check(view.hzAt(view.top) == band.high && view.bottomHz == band.high - 2000,
          "Following the VFO should stop at the edge of the capture band.");

    const ReceiverBand coverage{-10000, 10000, 2000};
    const ReceiverBand firstView{-6000, -2000, 1000}, secondView{2000, 6000, 1000};
    Receiver::Spectrum spectrum{};
    for (std::size_t i = 0; i < spectrum.size(); ++i) {
        const double hz = coverage.low + (coverage.high - coverage.low) * static_cast<double>(i) /
                                        (spectrum.size() - 1);
        spectrum[i] = hz < 0 ? 0.75f : 0.25f;
    }
    Canvas lower, upper;
    cairo_set_antialias(lower.painter.get(), CAIRO_ANTIALIAS_NONE);
    cairo_set_antialias(upper.painter.get(), CAIRO_ANTIALIAS_NONE);
    paintBandScope(lower.painter.get(), width, height, coverage, spectrum, std::nullopt, true, {}, firstView);
    paintBandScope(upper.painter.get(), width, height, coverage, spectrum, std::nullopt, true, {}, secondView);
    const int traceY = height - 24 - (height - 24 - 8) * 3 / 4;
    const auto foreground = CanvasColors{}.foreground;
    const auto hasHighTrace = [&](const Canvas& canvas) {
        return canvas.pixel(30, traceY) == foreground || canvas.pixel(30, traceY - 1) == foreground;
    };
    check(hasHighTrace(lower) && !hasHighTrace(upper), "Band Scope did not select the bins in the followed span.");
    const int midpoint = (14 + width - 24) / 2;
    check(bandScopeFrequencyAt(width, height, midpoint, 40, coverage) == 0 &&
          bandScopeFrequencyAt(width, height, midpoint, 40, coverage, firstView) == -4000 &&
          bandScopeFrequencyAt(width, height, midpoint, 40, coverage, secondView) == 4000,
          "Band Scope mapped a click to the wrong frequency in the current span.");
    const auto audio = receiverBand(ReceiverMode::Audio);
    check(bandScopeFrequencyAt(width, height, midpoint, 40, audio) == 1550 &&
          bandScopeFrequencyAt(width, height, width - 24, 40, audio) == audio.high - 1,
          "Band Scope mapped an audio click outside the receiver coverage.");
    check(!bandScopeFrequencyAt(width, height, 13, 40, coverage) &&
          !bandScopeFrequencyAt(width, height, midpoint, height - 23, coverage),
          "Band Scope mapped a click outside the plot to a frequency.");
    const std::vector<Channel> channels = {
        {1, -3990, 20, L"", L"", L"", L"", L""},
        {2, -4000, 20, L"", L"", L"", L"", L""},
        {3, 4000, 20, L"", L"", L"", L"", L""},
    };
    check(bandScopeChannelAt(width, height, midpoint, 40, coverage, channels, firstView) == 2 &&
          bandScopeChannelAt(width, height, midpoint, 40, coverage, channels, secondView) == 3,
          "Band Scope did not snap to the nearest visible decoder.");
    check(!bandScopeChannelAt(width, height, midpoint - 9, 40, coverage, channels, firstView) &&
          !bandScopeChannelAt(width, height, midpoint, height - 23, coverage, channels, firstView),
          "Band Scope snapped outside the click tolerance or plot.");
}

void verifyScopeRfGrid() {
    constexpr ReceiverBand audio{100, 3100, 500};
    constexpr std::int64_t origin = 2400000100LL;
    constexpr CanvasColors colors{0, 0xffffff, 0xffffff};
    const Receiver::Spectrum spectrum{};
    Canvas upper, lower, unknown;
    paintBandScope(upper.painter.get(), width, height, audio, spectrum, {}, false, colors, {}, origin);
    paintBandScope(lower.painter.get(), width, height, audio, spectrum, {}, false, colors, {}, origin, -1);
    paintBandScope(unknown.painter.get(), width, height, audio, spectrum, {}, false, colors);
    const auto gridAt = [](const Canvas& canvas, int hz) {
        const auto x = static_cast<int>(std::lround(14 + (hz - audio.low) * (width - 24 - 14) / 3000.0));
        return canvas.pixel(x - 1, 40) || canvas.pixel(x, 40) || canvas.pixel(x + 1, 40);
    };
    check(gridAt(upper, 900) && !gridAt(lower, 900) && !gridAt(unknown, 900),
          "Band Scope did not align upper-sideband ticks to absolute RF.");
    check(gridAt(lower, 1100) && !gridAt(upper, 1100) && !gridAt(unknown, 1100),
          "Band Scope did not align lower-sideband ticks to absolute RF.");
    check(gridAt(unknown, 1000), "Band Scope lost the offset scale without an RF reference.");
}

void verifyScrollIndicator(const SignalDisplay& display, BandmapLayout layout) {
    layout.left = 10;
    const auto band = receiverBand(ReceiverMode::SdrIq, 250000);
    const auto yTop = layout.frequency.top;
    const auto yBottom = layout.frequency.bottom - 1;
    constexpr int x = 5;
    Canvas lower, upper, full;
    layout.frequency.bottomHz = band.low;
    display.paintOverlay(lower.painter.get(), layout, band, {}, 0, true);
    layout.frequency.bottomHz += band.high - layout.frequency.hzAt(yTop);
    display.paintOverlay(upper.painter.get(), layout, band, {}, 0, true);
    check(lower.pixel(x, yTop) == upper.pixel(x, yBottom) &&
          lower.pixel(x, yBottom) == upper.pixel(x, yTop) &&
          lower.pixel(x, yTop) != lower.pixel(x, yBottom),
          "The scroll indicator did not follow the visible frequency range.");
    Canvas cwOnly;
    BandmapLabelOptions options;
    options.cwDecodeSpan = {{0, 62500}};
    display.paintOverlay(cwOnly.painter.get(), layout, band, {}, 0, true, options);
    const int quarter = (layout.frequency.bottom - yTop) / 4;
    constexpr int markerX = 8;
    check(cwOnly.pixel(markerX, yTop + quarter + 2) != upper.pixel(markerX, yTop + quarter + 2) &&
          cwOnly.pixel(markerX, yTop + quarter - 2) == upper.pixel(markerX, yTop + quarter - 2) &&
          cwOnly.pixel(markerX, yTop + 2 * quarter + 2) == upper.pixel(markerX, yTop + 2 * quarter + 2),
          "The CW decoding marker did not show its position within the full receiver band.");
    layout.frequency.bottomHz = band.low;
    layout.frequency.hzPerPixel = 2000;
    display.paintOverlay(full.painter.get(), layout, band, {}, 0, true);
    check(full.pixel(x, yTop) == lower.pixel(x, yBottom) &&
          full.pixel(x, yBottom) == lower.pixel(x, yBottom),
          "The scroll indicator should fill its track when the entire band is visible.");
}

void verifyLabels() {
    std::vector<morsedec_character> characters;
    auto append = [&](std::string_view word, morsedec_word_type type, bool lowSnr = false, int wordEnd = 1) {
        for (std::size_t i = 0; i < word.size(); ++i)
            characters.push_back({static_cast<unsigned char>(word[i]), type, characters.size(), lowSnr, 0,
                                  i + 1 == word.size() ? wordEnd : 0});
    };
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    append("W1AW", MORSEDEC_WORD_CALLSIGN);
    append("K1ABC", MORSEDEC_WORD_CALLSIGN);
    append("N0ABC", MORSEDEC_WORD_CALLSIGN);
    const auto n0abcLastClear = characters.back().ordinal;
    append("N0ABC", MORSEDEC_WORD_CALLSIGN, true);
    append("W1AW", MORSEDEC_WORD_CALLSIGN);
    const auto w1awLastClear = characters.back().ordinal;
    append("VE3XYZ", MORSEDEC_WORD_CALLSIGN);
    append("K3ABC", MORSEDEC_WORD_PROVISIONAL);
    append("5NN", MORSEDEC_WORD_REPORT);
    Channel channel{};
    decodeChannelText(channel, characters.data(), characters.size());
    check(channel.verifiedCalls == L"CQ W1AW", "Verification accepted an unrepeated or weak call.");
    check(channel.allCalls == L"VE3XYZ CQ W1AW N0ABC", "All Calls did not retain the three latest distinct calls.");
    check(channel.text == L"CQ DE W1AW K1ABC N0ABC N0ABC W1AW VE3XYZ K3ABC 5NN ",
          "Raw Text lost decoded characters.");
    const std::vector<CallsignSpan> spans{{6, 4}, {11, 5}, {17, 5}, {23, 5}, {29, 4}, {34, 6}};
    check(channel.callsignSpans == spans, "Callsign spans did not match the classified occurrences.");
    check(channel.report, "The 5NN report was not recognized.");
    for (const auto& call : channel.decodedCalls) {
        if (call.word == L"N0ABC")
            check(call.lastClearOrdinal == n0abcLastClear, "A weak repeat advanced the last clear decode.");
        if (call.word == L"W1AW")
            check(call.lastClearOrdinal == w1awLastClear, "A clear repeat did not advance the last clear decode.");
    }
    characters.clear();
    append("DE", MORSEDEC_WORD_DICTIONARY);
    append("K1ABC", MORSEDEC_WORD_CALLSIGN);
    Channel ownCall{};
    decodeChannelText(ownCall, characters.data(), characters.size());
    check(ownCall.decodedCalls.size() == 1 && ownCall.decodedCalls.front().de && !ownCall.decodedCalls.front().cq,
          "An own-station DE call was not distinguished from a CQ.");

    ChannelTextCache cache;
    const auto read = [&]() -> const Channel& { return cache.read(characters.data(), characters.size(), false); };
    check(read().callsigns == L"K1ABC" && read().text == ownCall.text, "An unchanged snapshot lost its call.");
    characters.back().word_type = MORSEDEC_WORD_PROVISIONAL;
    check(read().decodedCalls.empty(), "A provisional revision kept a stale call.");
    characters.back().word_type = MORSEDEC_WORD_CALLSIGN;
    characters.back().low_snr = 1;
    check(read().callsigns.empty() && read().decodedCalls.size() == 1, "A weak revision became a clear copy.");
    characters.back().low_snr = 0;
    check(read().callsigns == L"K1ABC", "Restored confidence did not validate the call.");
    ++characters.back().ordinal;
    check(read().decodedCalls.back().lastClearOrdinal == characters.back().ordinal, "A fresh repeat lost its ordinal.");
    characters.back().character = 'D';
    check(read().callsigns == L"K1ABD", "A corrected letter left the old call in the cache.");
    characters.back().word_end = 0;
    check(read().decodedCalls.empty(), "A revised word boundary kept a stale call.");
    characters.clear();
    check(cache.read(nullptr, 0, false).text.empty(), "An empty snapshot retained text.");

    const auto decodedCq = [&](bool weakCall = false) {
        append("W1AW", MORSEDEC_WORD_CALLSIGN, weakCall);
        Channel result{};
        decodeChannelText(result, characters.data(), characters.size());
        characters.clear();
        check(result.decodedCalls.size() == 1 && result.decodedCalls.front().word == L"W1AW",
              "The CQ preamble introduced a spurious callsign.");
        return result.decodedCalls.front().cq;
    };
    append("TEST", MORSEDEC_WORD_DICTIONARY);
    check(decodedCq(), "TEST followed by a callsign was not marked CQ.");
    append("TEST", MORSEDEC_WORD_DICTIONARY, true);
    check(!decodedCq(), "A weak TEST marked a call.");
    append("TEST", MORSEDEC_WORD_PROVISIONAL);
    check(!decodedCq(), "A provisional TEST marked a call.");
    append("TEST", MORSEDEC_WORD_DICTIONARY, false, 2);
    check(!decodedCq(), "TEST carried through a longer break.");
    append("TEST", MORSEDEC_WORD_DICTIONARY);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(), "Standalone TEST carried through an intervening word.");
    append("TEST", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(true), "TEST marked a weak call.");
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("WWA", MORSEDEC_WORD_GENERIC);
    check(decodedCq(), "CQ WWA did not mark the following callsign.");
    append("WWA", MORSEDEC_WORD_GENERIC);
    check(!decodedCq(), "WWA alone was treated as a CQ.");
    for (const auto qualifier : {"DX", "EU", "TEST", "WWA", "POTA", "SOTA", "QRP"}) {
        append("CQ", MORSEDEC_WORD_DICTIONARY);
        append(qualifier, MORSEDEC_WORD_GENERIC);
        append("DE", MORSEDEC_WORD_DICTIONARY);
        check(decodedCq(), "A directed, contest, or activity CQ was missed.");
    }
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("TEST", MORSEDEC_WORD_DICTIONARY);
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("POTA", MORSEDEC_WORD_GENERIC);
    append("20M", MORSEDEC_WORD_CALLSIGN);
    check(decodedCq(), "Repeated CQs and multiple qualifiers should lead to a single CQ callsign.");
    append("cq", MORSEDEC_WORD_PROSIGN);
    append("dx", MORSEDEC_WORD_PROSIGN);
    check(decodedCq(), "The CQ prosign was missed.");

    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("DX", MORSEDEC_WORD_GENERIC, true);
    check(!decodedCq(), "A weak qualifier carried CQ context.");
    append("CQ", MORSEDEC_WORD_PROVISIONAL);
    check(!decodedCq(), "A provisional CQ marked a call.");
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(true), "A weak call was marked CQ.");
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("599", MORSEDEC_WORD_REPORT);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(), "A CQ carried through an unrelated exchange.");
    append("CQ", MORSEDEC_WORD_DICTIONARY);
    append("DX", MORSEDEC_WORD_GENERIC, false, 2);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(), "A CQ carried through a longer break.");

    append("VVV", MORSEDEC_WORD_GENERIC);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    check(decodedCq(), "VVV DE did not mark the following callsign as CQ.");
    append("VVVV", MORSEDEC_WORD_GENERIC);
    check(decodedCq(), "Grouped Vs without DE did not mark the following callsign as CQ.");
    append("V", MORSEDEC_WORD_GENERIC);
    append("V", MORSEDEC_WORD_GENERIC);
    append("V", MORSEDEC_WORD_GENERIC);
    check(decodedCq(), "Spaced Vs did not mark the following callsign as CQ.");
    append("VV", MORSEDEC_WORD_GENERIC);
    append("DE", MORSEDEC_WORD_DICTIONARY);
    check(!decodedCq(), "Two Vs were mistaken for a CQ.");
    append("VVV", MORSEDEC_WORD_GENERIC, true);
    check(!decodedCq(), "A weak run of Vs marked the following callsign as CQ.");
    append("VVV", MORSEDEC_WORD_GENERIC, false, 2);
    check(!decodedCq(), "A run of Vs carried CQ context through a longer break.");
}

void verifyContestCq() {
    std::vector<morsedec_character> characters;
    const auto add = [&](std::string_view word, morsedec_word_type type, int gap, bool weak = false) {
        for (auto c : word)
            characters.push_back({static_cast<unsigned char>(c), type, characters.size(), weak, 0, 0});
        characters.back().word_end = gap;
    };
    const auto contact = [&](std::string_view caller) {
        add(caller, MORSEDEC_WORD_CALLSIGN, 1);
        add("5NN", MORSEDEC_WORD_REPORT, 1);
        add("A8", MORSEDEC_WORD_GENERIC, 2);
    };
    const auto thanks = [&](std::string_view call) {
        add("TU", MORSEDEC_WORD_DICTIONARY, 1);
        add(call, MORSEDEC_WORD_CALLSIGN, 2);
    };
    const auto decode = [&] {
        Channel channel{};
        decodeChannelText(channel, characters.data(), characters.size(), true);
        return channel;
    };
    const auto expect = [&](std::wstring_view expected) {
        const auto channel = decode();
        int marked = 0;
        for (const auto& call : channel.decodedCalls) {
            if (!call.cq) continue;
            check(call.word == expected, "Wrong station marked CQ in a contest exchange.");
            ++marked;
        }
        check(marked == (expected.empty() ? 0 : 1), "Unexpected number of contest CQ stations.");
    };

    // Decoded 14 MHz exchange. The two stations receiving reports are not the runner.
    contact("JH1FNU");
    thanks("RM9I");
    expect(L"");
    contact("9A4NA");
    thanks("RM9I");
    expect(L"RM9I");
    Channel off{};
    decodeChannelText(off, characters.data(), characters.size());
    const auto on = decode();
    ChannelTextCache cache;
    check(cache.read(characters.data(), characters.size(), false).verifiedCalls == L"RM9I" &&
          cache.read(characters.data(), characters.size(), true).verifiedCalls == L"CQ RM9I" &&
          cache.read(characters.data(), characters.size(), false).verifiedCalls == L"RM9I",
          "Changing contest CQ mode did not refresh cached calls.");
    check(off.verifiedCalls == L"RM9I" && on.verifiedCalls == L"CQ RM9I" &&
          on.allCalls == L"CQ RM9I 9A4NA JH1FNU" && off.text == on.text &&
          off.callsignSpans == on.callsignSpans && on.decodedCalls.back().clearCopies == 2,
          "Contest CQ should default off and preserve verification and the transcript.");
    const auto original = characters;
    add("CQ", MORSEDEC_WORD_DICTIONARY, 1);
    add("W1AW", MORSEDEC_WORD_CALLSIGN, 2);
    expect(L"W1AW");
    characters = original;
    contact("RM9I");
    expect(L"");
    characters = original;
    for (int i = 0; i < 33; ++i) add("R", MORSEDEC_WORD_GENERIC, 2);
    expect(L"");

    characters.clear();
    thanks("AH2R");
    thanks("AH2R");
    expect(L"");
    add("I", MORSEDEC_WORD_REPORT, 2);
    thanks("AH2R");
    expect(L"");
    contact("JR2PMT");
    const auto pending = characters;
    thanks("AS2R"); // A one-off variation heard on the same 21 MHz channel.
    expect(L"");
    for (const auto type : {MORSEDEC_WORD_DICTIONARY, MORSEDEC_WORD_PROVISIONAL}) {
        characters = pending;
        add("TU", type, 1, type == MORSEDEC_WORD_DICTIONARY);
        add("AH2R", MORSEDEC_WORD_CALLSIGN, 2);
        expect(L"");
    }
    characters = pending;
    add("TU", MORSEDEC_WORD_DICTIONARY, 2);
    add("AH2R", MORSEDEC_WORD_CALLSIGN, 2);
    expect(L"");
    characters = pending;
    add("TU", MORSEDEC_WORD_DICTIONARY, 1);
    add("AH2R", MORSEDEC_WORD_CALLSIGN, 2, true);
    expect(L"");
    characters = pending;
    add("TU", MORSEDEC_WORD_DICTIONARY, 1);
    contact("AH2R");
    expect(L"");
    characters = pending;
    add("TNX", MORSEDEC_WORD_DICTIONARY, 1);
    add("AH2R", MORSEDEC_WORD_CALLSIGN, 2);
    expect(L"AH2R");

    characters.clear();
    add("TU", MORSEDEC_WORD_DICTIONARY, 1);
    add("XV9T", MORSEDEC_WORD_CALLSIGN, 1);
    add("TEST", MORSEDEC_WORD_PROSIGN, 2);
    add("XV9T", MORSEDEC_WORD_CALLSIGN, 1);
    add("XV9T", MORSEDEC_WORD_CALLSIGN, 1);
    expect(L"");
    add("TEST", MORSEDEC_WORD_PROSIGN, 2);
    expect(L"XV9T");
    thanks("W1AW");
    expect(L"");
}

void verifyScrollingCaption(const SignalDisplay& display, ReceiverBand band, BandmapLayout layout,
                            bool showReports) {
    Channel channel{};
    channel.hz = 800;
    channel.report = true;
    const auto y = layout.frequency.yAt(channel.hz);
    const std::wstring prefix(36, L'W');
    Canvas before, after;
    channel.text = prefix + L" END";
    display.paintOverlay(before.painter.get(), layout, band, {channel}, 0, true,
                         {BandmapLabelMode::RawText, showReports});
    channel.text = prefix + L" NOW";
    display.paintOverlay(after.painter.get(), layout, band, {channel}, 0, true,
                         {BandmapLabelMode::RawText, showReports});

    bool showedNewText = false;
    for (int row = y - 8; row <= y + 8; ++row) {
        for (int x = layout.scaleRight + 52; x < layout.right - 12; ++x) {
            if (before.pixel(x, row) != after.pixel(x, row)) showedNewText = true;
        }
        for (int x = layout.right - 12; x < layout.right; ++x) {
            check(before.pixel(x, row) == 0xf8fafa && after.pixel(x, row) == 0xf8fafa,
                  "Scrolling decoded text filled the right margin.");
        }
    }
    check(showedNewText, "Scrolling hid the newest decoded text.");
}

void verifyCaptionFont(const SignalDisplay& display, ReceiverBand band, BandmapLayout layout) {
    Channel channel{};
    channel.hz = 800;
    const int y = layout.frequency.yAt(channel.hz);
    const auto captionEnd = [&](const wchar_t* caption) {
        Canvas canvas;
        channel.text = caption;
        display.paintOverlay(canvas.painter.get(), layout, band, {channel}, 0, true,
                             {BandmapLabelMode::RawText});
        for (int x = layout.right - 1; x >= layout.scaleRight + 22; --x) {
            for (int row = y - 8; row <= y + 8; ++row) {
                if (canvas.pixel(x, row) != 0xf8fafa) return x;
            }
        }
        return -1;
    };
    const int end = captionEnd(L"iiii X");
    check(end >= 0 && end == captionEnd(L"WWWW X"), "Decoded text glyphs have different advances.");
}

void verifyCallsignHighlight(const SignalDisplay& display, ReceiverBand band, BandmapLayout layout) {
    Channel channel{};
    channel.hz = 800;
    channel.text = std::wstring(36, L'W') + L" W1AW TEST";
    Canvas plain, colored;
    const BandmapLabelOptions options{BandmapLabelMode::RawText};
    display.paintOverlay(plain.painter.get(), layout, band, {channel}, 0, true, options);
    channel.callsignSpans = {{37, 4}};
    display.paintOverlay(colored.painter.get(), layout, band, {channel}, 0, true, options);
    const int y = layout.frequency.yAt(channel.hz);
    bool highlighted = false;
    bool plainText = false;
    for (int row = y - 8; row <= y + 8; ++row) {
        for (int x = layout.scaleRight + 22; x < layout.right - 14; ++x) {
            const auto original = plain.pixel(x, row);
            const auto tint = colored.pixel(x, row);
            highlighted |= original != tint;
            plainText |= original == tint && original != 0xf8fafa;
        }
    }
    check(highlighted && plainText, "The clipped Raw Text caption did not color only the callsign.");
}

void verifyNearbySignals(const SignalDisplay& display, ReceiverBand band, BandmapLayout layout) {
    // The two carriers from the reported recording round to rows four pixels apart.
    const std::vector<Channel> channels{
        {1, 430, 16, L"YU1UA I YU1UA", L"", L"", L"", L"", false, MORSEDEC_STATE_DECODING},
        {2, 461, 33, L"JA0BJY 5NN TT5 TU ? ? ?", L"", L"", L"", L"", false, MORSEDEC_STATE_DECODING},
    };
    const BandmapLabelOptions options{BandmapLabelMode::RawText};
    const auto positions = placeBandmapLabels(layout, channels, 0, options);
    check(positions.size() == 2, "A nearby decoder hid an independent decoded caption.");
    check(positions[0].channelIndex == 1 && positions[1].channelIndex == 0 &&
              positions[0].markerY == layout.frequency.yAt(461) &&
              positions[1].markerY == layout.frequency.yAt(430),
          "The nearby captions lost their frequency anchors.");
    check(positions[1].labelY - positions[0].labelY >= 17, "Nearby captions overlap.");
    const auto selected = placeBandmapLabels(layout, channels, 2, options);
    check(selected.size() == 2 && selected[0].labelY == selected[0].markerY,
          "Selection hid a nearby caption or moved the selected caption off its marker.");

    Canvas canvas;
    display.paintOverlay(canvas.painter.get(), layout, band, channels, 0, true, options);
    for (const auto& row : positions) {
        bool textVisible = false;
        for (int x = layout.labelLeft(); x < layout.labelRight(); ++x) {
            for (int y = row.labelY - 6; y < row.labelY + 6; ++y)
                textVisible |= canvas.pixel(x, y) != 0xf8fafa;
        }
        check(textVisible, "A placed caption was not rendered.");
    }
}

void verifyAdaptiveWaterfall() {
    SignalDisplay display;
    display.configure({50, 50, 50, false});
    const auto band = receiverBand(ReceiverMode::TciIq, 384000);
    constexpr WaterfallBins bins{-16384, 32768, 384000.0 / 32768};
    constexpr int carrierBin = -1024;
    constexpr int carrierHz = -12000;
    std::vector<std::uint8_t> frames(2 * bins.count);
    frames[carrierBin - bins.first] = 255;
    frames[carrierBin + 4 - bins.first] = 255;
    display.append(bins, frames);

    const FrequencyView wide{0, 385, band.low, 1000};
    const FrequencyView zoomed{0, 101, carrierHz - 50, 1};
    const auto greenAt = [&](const FrequencyView& view, int hz, int column) {
        return display.pixels(column)[view.yAt(hz)].green;
    };
    display.project(wide, band, wide.bottom);
    check(greenAt(wide, carrierHz, 0) > 240, "A narrow carrier disappeared from the wide waterfall.");
    check(greenAt(wide, carrierHz, 1) == waterfallBackground.green, "The carrier leaked into the silent frame.");

    display.project(zoomed, band, zoomed.bottom);
    check(greenAt(zoomed, carrierHz, 0) > 240, "Zoom misplaced a carrier from the stored history.");
    check(greenAt(zoomed, carrierHz + 47, 0) > 240, "Zoom failed to resolve two carriers in the same wide row.");
    check(greenAt(zoomed, carrierHz + 4, 0) > waterfallBackground.green &&
          greenAt(zoomed, carrierHz + 20, 0) == waterfallBackground.green,
          "Zoom did not interpolate the original FFT bins.");
    display.project(zoomed, band, zoomed.bottom * 2);
    const int centerRow = zoomed.yAt(carrierHz) * 2;
    check(display.pixels()[centerRow].green > 230,
          "High-DPI projection moved the carrier away from its ruler position.");

    auto panned = zoomed;
    panned.bottomHz += 2000;
    display.project(panned, band, panned.bottom);
    check(greenAt(panned, panned.bottomHz, 0) == waterfallBackground.green,
          "Panning included bins from outside the visible span.");
    display.project(zoomed, band, zoomed.bottom);
    check(greenAt(zoomed, carrierHz, 0) > 240, "Panning back lost the historical carrier.");
    const auto revision = display.revision();
    frames.resize(bins.count);
    display.append(bins, frames);
    display.project(zoomed, band, zoomed.bottom);
    check(display.revision() == revision && greenAt(zoomed, carrierHz, 2) > 240,
          "Appending a frame did not update the cached waterfall column.");
    display.project(zoomed, {carrierHz + 20, band.high, band.tick}, zoomed.bottom);
    check(greenAt(zoomed, carrierHz, 0) == waterfallBackground.green,
          "Bins outside the passband were displayed.");
    display.clear();
    display.project(zoomed, band, zoomed.bottom);
    check(display.nextColumn() == 0 && greenAt(zoomed, carrierHz, 0) == waterfallBackground.green,
          "Reprojecting after a reset exposed old history.");

    constexpr std::int64_t origin = 14050000;
    const WaterfallRange interested{carrierHz - 50, carrierHz + 50};
    const WaterfallBins narrowBins{carrierBin - 2, 5, bins.hzPerBin};
    display.setRange(interested, origin);
    display.append(narrowBins, {0, 0, 255, 0, 0}, origin);
    constexpr int shift = 3000, pan = 20;
    auto retuned = zoomed;
    retuned.bottomHz += pan - shift;
    display.setRange({interested.low + pan - shift, interested.high + pan - shift}, origin + shift);
    display.project(retuned, band, retuned.bottom, origin + shift);
    check(display.framesWritten() == 1 && greenAt(retuned, carrierHz - shift, 0) > 240,
          "An overlapping retune lost or misplaced the historical carrier.");
    check(greenAt(retuned, carrierHz + 70 - shift, 0) == waterfallBackground.green,
          "The newly exposed frequency range reused an old waterfall value.");
    const int shiftedBin = carrierBin - static_cast<int>(shift / bins.hzPerBin);
    display.append({shiftedBin + 5, 5, bins.hzPerBin}, {0, 255, 0, 0, 0}, origin + shift);
    check(greenAt(retuned, carrierHz + 70 - shift, 1) > 240,
          "The newly exposed frequency range did not receive live data.");
    display.setRange(interested, origin + 100000);
    display.project(zoomed, band, zoomed.bottom, origin + 100000);
    check(display.framesWritten() == 0 && greenAt(zoomed, carrierHz, 0) == waterfallBackground.green,
          "A retune to a non-overlapping span kept the previous history.");
}

void verifyWideWaterfall() {
    SignalDisplay display;
    display.configure({50, 50, 50, false});
    const FrequencyView view{0, 5, -2, 1};
    const ReceiverBand band{-10, 10, 1};
    int written = 0;
    const auto append = [&](int count) {
        for (int i = 0; i < count; ++i) {
            const auto level = static_cast<std::uint8_t>(written++ % 7 == 0 ? 255 : 0);
            display.append({-1, 3, 1}, {level, level, level});
        }
    };
    const auto verifyWidth = [&](int width, int expected) {
        display.project(view, band, 5);
        const int right = 10 + width;
        int x = right - expected;
        for (auto span : display.historySpans(10, right)) {
            check(span.x == x, "Gap in wide waterfall history.");
            for (int i = 0; i < span.count; ++i, ++x) {
                const auto pixel = display.pixels(span.first + i)[view.yAt(0)];
                check((pixel.green > 240) == ((written - (right - x)) % 7 == 0),
                      "Resizing changed the age of a waterfall column.");
            }
        }
        check(x == right, "Waterfall did not fill the expected width.");
    };
    const int initial = display.columns();
    append(initial + 43);
    verifyWidth(initial, initial);
    display.ensureColumns(1920);
    verifyWidth(1920, initial);
    append(1920 - initial + 19);
    verifyWidth(1920, 1920);
    display.ensureColumns(3840);
    append(200);
    verifyWidth(3840, 2120);
    append(2000);
    verifyWidth(3840, 3840);
    display.ensureColumns(800);
    verifyWidth(800, 800);
    verifyWidth(3840, 3840);
}

void verifyWaterfallPan() {
    SignalDisplay cached, reference;
    const ReceiverBand band{-500, 500, 100};
    FrequencyView view{2, 66, -256, 8};
    constexpr int rows = 96; // 150% scaling
    constexpr WaterfallBins bins{-50, 100, 10};
    std::vector<std::uint8_t> frames(cached.columns() * bins.count);
    for (std::size_t i = 0; i < frames.size(); ++i) frames[i] = static_cast<std::uint8_t>(i * 13);
    for (auto* display : {&cached, &reference}) {
        display->configure({});
        display->append(bins, frames);
    }
    cached.project(view, band, rows);
    for (int pixels : {30, -20, -30, 30, 2, 1, -1, 64, -64}) {
        view.bottomHz += pixels * view.hzPerPixel;
        for (auto* display : {&cached, &reference})
            display->append({-1, 3, bins.hzPerBin}, {40, 80, 200});
        const auto update = cached.project(view, band, rows);
        const int expected = pixels % 2 ? rows : std::abs(pixels) * 3 / 2;
        check(update.count == expected, "Pan updated the wrong number of waterfall rows.");
        const int first = pixels > 0 ? cached.topRow() : (cached.topRow() + rows - expected) % rows;
        check(update.first == first, "Pan uploaded the wrong edge of the waterfall.");
        const auto top = cached.topRow();
        const auto revision = cached.revision();
        const WaterfallSettings appearance{50 + pixels / 2, 60, 40, pixels > 0};
        cached.configure(appearance);
        reference.configure(appearance);
        check(cached.revision() != revision && !cached.project(view, band, rows).count && cached.topRow() == top,
              "Palette adjustment invalidated the waterfall projection.");
        reference.project(view, band, rows + 1); // Force a full projection from the original FFT history.
        reference.project(view, band, rows);
        for (int row = 0; row < rows; ++row) {
            const int physical = (cached.topRow() + row) % rows;
            for (int column = 0; column < cached.columns(); ++column)
                check(std::memcmp(cached.pixels(column) + physical, reference.pixels(column) + row, sizeof(Rgba)) == 0,
                      "Panning while receiving changed historical or live waterfall pixels.");
        }
        check(!cached.project(view, band, rows).count, "An unchanged view reprojected history.");
    }
}

void verify() {
    verifyLabels();
    verifyContestCq();
    verifyAdaptiveWaterfall();
    verifyWaterfallPan();
    verifyWideWaterfall();
    SignalDisplay display;
    display.configure({50, 50, 50, false});
    const auto band = receiverBand(ReceiverMode::Audio);
    const WaterfallBins bins{band.low, band.high - band.low + 1, 1};
    std::vector<std::uint8_t> keyed(bins.count), silence(bins.count);
    keyed[800 - band.low] = 255;
    for (int i = 0; i < 1630; ++i) display.append(bins, i % 16 < 8 ? keyed : silence);
    const std::vector<Channel> channels = {
        {1, 800, 20, L"N0ABC TEST 5NN", L"N0ABC", L"", L"N0ABC", L"", true, MORSEDEC_STATE_PAUSE},
        {2, 1200, 20, L"CQ K1ABC", L"K1ABC", L"CQ K1ABC", L"CQ K1ABC", L"", false, MORSEDEC_STATE_DECODING},
        {3, 1500, 20, L"Locked", L"", L"", L"", L"", false, MORSEDEC_STATE_LOCKED_PAUSE},
        {4, 1700, 20, L"Locked", L"", L"", L"", L"", false, MORSEDEC_STATE_LOCKED_DECODING},
        {5, 1850, 20, L"Acquiring", L"", L"", L"", L"", false, MORSEDEC_STATE_NONE},
    };
    Canvas small, large, selected, all, raw, reports;
    const BandmapLayout compact{0, 330, 390, 630, {0, 230, 200, 8}};
    const BandmapLayout expanded{0, 500, 560, 750, {0, 400, 200, 8}};
    const BandmapLayout narrowLabels{0, 330, 390, 526, {0, 230, 200, 8}};
    verifyScrollingCaption(display, band, narrowLabels, false);
    verifyScrollingCaption(display, band, compact, true);
    verifyCaptionFont(display, band, compact);
    verifyCanvasColors(display, band, compact);
    verifyFollowedSpectrum();
    verifyScopeRfGrid();
    verifyScrollIndicator(display, compact);
    verifyCallsignHighlight(display, band, narrowLabels);
    verifyNearbySignals(display, band, compact);
    const FrequencyView iq{0, 230, -3840, 32};
    const auto& f = compact.frequency;
    check(cairo_status(small.painter.get()) == CAIRO_STATUS_SUCCESS, "Could not allocate the Cairo surface.");
    check(f.yAt(800) - f.yAt(1200) == 50, "Mono frequency scale is incorrect.");
    check(expanded.frequency.yAt(800) - expanded.frequency.yAt(1200) == 50, "Resize changed the frequency scale.");
    check(iq.yAt(-3200) - iq.yAt(0) == 100 && iq.hzAt(iq.yAt(-3200)) == -3200,
          "Signed I/Q viewport mapping is incorrect.");
    auto radio = compact;
    radio.frequency.bottomHz = -800;
    radio.rfCenterHz = 14000125;
    for (const auto radioBand : {receiverBand(ReceiverMode::SdrIq, 3000),
                                 receiverBand(ReceiverMode::SdrIq, 250000)}) {
        Canvas ruler;
        display.paintOverlay(ruler.painter.get(), radio, radioBand, {}, 0, true);
        const int x = radio.waterfallRight + 5;
        check(ruler.pixel(x, radio.frequency.yAt(-125)) != 0xf8fafa &&
              ruler.pixel(x, radio.frequency.yAt(375)) != 0xf8fafa,
              "Absolute radio ticks should stay 500 Hz apart at the fixed scale.");
    }
    display.paintOverlay(small.painter.get(), compact, band, channels, 0, true);
    checkFixedWidth(small, "The waterfall frequency ruler is not monospace.");
    Canvas idle;
    SignalDisplay empty;
    empty.paintOverlay(idle.painter.get(), compact, band, {}, 0, false);
    checkFixedWidth(idle, "The waterfall startup prompt is not monospace.");
    Canvas shortIdle;
    auto shortLayout = compact;
    shortLayout.frequency.top = 20;
    shortLayout.frequency.bottom = 29;
    empty.paintOverlay(shortIdle.painter.get(), shortLayout, band, {}, 0, false);
    int promptPixels = 0;
    for (int y = 0; y < 50; ++y) {
        for (int x = shortLayout.left + 12; x < shortLayout.waterfallRight - 12; ++x) {
            if (!shortIdle.pixel(x, y)) continue;
            check(y >= 21 && y < 28, "The startup prompt overflowed the short waterfall.");
            ++promptPixels;
        }
    }
    check(promptPixels > 100, "The startup prompt disappeared in the short waterfall.");
    display.paintOverlay(large.painter.get(), expanded, band, channels, 0, true);
    display.paintOverlay(selected.painter.get(), compact, band, channels, 1, true);
    display.paintOverlay(all.painter.get(), compact, band, channels, 0, true, {BandmapLabelMode::AllCalls});
    display.paintOverlay(raw.painter.get(), compact, band, channels, 0, true, {BandmapLabelMode::RawText});
    display.paintOverlay(reports.painter.get(), compact, band, channels, 0, true,
                         {BandmapLabelMode::VerifiedCalls, true});
    const auto hasLabel = [&](const Canvas& canvas) {
        for (int x = 413; x < 520; ++x)
            for (int y = f.yAt(800) - 6; y <= f.yAt(800) + 5; ++y)
                if (canvas.pixel(x, y) != 0xf8fafa) return true;
        return false;
    };
    check(!hasLabel(small), "Verified Calls displayed a single occurrence or a hidden report.");
    check(hasLabel(all) && hasLabel(raw), "All Calls and Raw Text need to show the decoded label.");
    check(reports.pixel(412, f.yAt(800) - 6) == 0xf3dbe8, "The 599 badge did not appear.");
    check(small.pixel(100, f.yAt(1000)) == 0, "A ruler tick crossed the waterfall.");
    check(small.pixel(333, f.yAt(1000)) != small.pixel(333, f.yAt(1000) + 2),
          "The major ruler tick is missing.");
    check(small.pixel(402, f.yAt(800)) == 0x677783, "Paused state uses the wrong marker.");
    Canvas bandmapOnly;
    auto noSpectrogram = compact;
    noSpectrogram.waterfallRight = noSpectrogram.left;
    noSpectrogram.scaleRight = noSpectrogram.left + 60;
    display.paintOverlay(bandmapOnly.painter.get(), noSpectrogram, band, channels, 1, false);
    check(bandmapOnly.pixel(noSpectrogram.scaleRight + 12, f.yAt(800)) == 0x677783,
          "The bandmap marker vanished when the spectrogram was hidden.");
    check(bandmapOnly.pixel(noSpectrogram.left + 3, f.yAt(1000)) != CanvasColors{}.background,
          "The bandmap lost the frequency ruler when the spectrogram was hidden.");
    check(large.pixel(572, expanded.frequency.yAt(800)) == 0x677783, "Resize moved the decoder off its frequency row.");
    check(small.pixel(402, f.yAt(1200)) == 0x008365, "Decoding state uses the wrong marker.");
    check(small.pixel(402, f.yAt(1500)) == 0x77549e, "Locked pause uses the wrong marker.");
    check(small.pixel(402, f.yAt(1700)) == 0x2869b1, "Locked decoding uses the wrong marker.");
    check(small.pixel(402, f.yAt(1850)) == 0x9a6400, "Acquisition uses the wrong marker.");
    check(selected.pixel(402, f.yAt(800)) == 0x677783, "Selection masked the decoder's current state.");
    Canvas pinned;
    BandmapLabelOptions pinOptions;
    pinOptions.pinnedHz = 800;
    display.paintOverlay(pinned.painter.get(), compact, band, {}, 0, true, pinOptions);
    const int markerY = f.yAt(800);
    for (const auto* marked : {&selected, &pinned}) {
        const int rulerX = compact.scaleRight - 5;
        check(marked->pixel(rulerX, markerY) != small.pixel(rulerX, markerY),
              "The selected or pinned frequency marker is missing from the ruler.");
        for (int x = compact.left; x < compact.waterfallRight; ++x)
            check(marked->pixel(x, markerY) == small.pixel(x, markerY), "A frequency marker crossed the waterfall.");
    }
    const auto sample = [&](BandmapLayout layout, int ago) {
        const auto view = layout.frequency;
        display.project(view, band, view.bottom - view.top);
        const int x = layout.waterfallRight - ago;
        for (auto span : display.historySpans(layout.left, layout.waterfallRight)) {
            if (x < span.x || x >= span.x + span.count) continue;
            const int row = view.yAt(800) - view.top;
            return display.pixels(span.first + x - span.x)[row];
        }
        throw std::runtime_error("The selected age fell outside the waterfall history.");
    };
    bool alternating = false;
    for (int ago = 5; ago <= 34; ++ago) {
        const auto signal = sample(compact, ago);
        check(sample(expanded, ago).green == signal.green,
              "Resize stretched the waterfall's time scale.");
        if (signal.green != sample(compact, ago + 8).green) {
            alternating = true;
            check(signal.green == waterfallBackground.green || (signal.green > 240 && signal.red < 80),
                  "The unchecked palette no longer produces bright cyan signals.");
        }
    }
    check(alternating, "The historical CW bursts did not render at the decoder frequency.");
    display.configure({});
    bool colorPeak = false;
    for (int ago = 5; ago <= 34; ++ago) {
        const auto signal = sample(compact, ago);
        if (signal.green == waterfallBackground.green) continue;
        check(signal.red > 220 && signal.green > 180 && signal.blue < 60,
              "The checked palette did not recolor stored strong signals to a warm highlight.");
        colorPeak = true;
    }
    check(colorPeak, "Changing palettes lost the historical CW bursts.");
    for (int x = 413; x < 520; ++x)
        check(small.pixel(x, f.yAt(800)) == 0xf8fafa, "Unconfirmed text expanded without a click.");
}
}

int main() {
    try {
        verify();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
