// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver.h"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace {
// Keep directed calls and event names in a CQ preamble without treating
// arbitrary text between CQ and a callsign as a qualifier.
constexpr std::wstring_view cqQualifiers[] = {
    L"DX", L"dx", L"AF", L"AS", L"EU", L"NA", L"OC", L"SA", L"JA", L"USA", L"VK", L"ZL",
    L"TEST", L"CONTEST", L"FD", L"SS", L"WW", L"WPX", L"NAQP", L"CWT",
    L"QRP", L"QRS", L"POTA", L"SOTA", L"WWFF", L"SKCC", L"FISTS",
    L"160M", L"80M", L"60M", L"40M", L"30M", L"20M", L"17M", L"15M", L"12M", L"10M", L"6M", L"2M"
};
}

void decodeChannelText(Channel& channel, const morsedec_character* characters, std::size_t count) {
    auto& calls = channel.decodedCalls;
    std::wstring word;
    std::size_t repeatedVs = 0;
    bool afterTest = false;
    bool classifiedCall = true, classifiedReport = true, clear = true, complete = true, cq = false, de = false;
    channel.text.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& character = characters[i];
        channel.text.push_back(character.character);
        channel.text.append(character.word_end, L' ');
        word.push_back(character.character);
        classifiedCall &= character.word_type == MORSEDEC_WORD_CALLSIGN;
        classifiedReport &= character.word_type == MORSEDEC_WORD_REPORT;
        clear &= !character.low_snr;
        complete &= character.word_type != MORSEDEC_WORD_PROVISIONAL;
        if (!character.word_end) continue;

        const bool trusted = clear && complete;
        const bool vPreamble = repeatedVs >= 3;
        const bool qualifier = cq && trusted &&
            std::find(std::begin(cqQualifiers), std::end(cqQualifiers), word) != std::end(cqQualifiers);
        if (classifiedCall && !qualifier)
            channel.callsignSpans.push_back({channel.text.size() - character.word_end - word.size(), word.size()});
        const auto digit = word.find_first_of(L"0123456789");
        if (classifiedCall && !qualifier && digit != std::wstring::npos && word.size() > digit + 1) {
            const bool cqCall = clear && (cq || vPreamble || afterTest);
            if (clear) {
                if (!channel.callsigns.empty()) channel.callsigns += L' ';
                channel.callsigns += word;
            }
            const auto old = std::find_if(calls.begin(), calls.end(),
                                          [&](const DecodedCall& call) { return call.word == word; });
            if (old == calls.end())
                calls.push_back({word, static_cast<int>(clear), cqCall, clear && de, clear ? character.ordinal : 0});
            else {
                old->clearCopies += clear;
                old->cq |= cqCall;
                old->de |= clear && de;
                if (clear) old->lastClearOrdinal = character.ordinal;
                std::rotate(old, old + 1, calls.end());
            }
        } else if (clear && complete) {
            if (word == L"QRL" || word == L"QRL?") channel.qrl = word;
            channel.report |= classifiedReport || word == L"599" || word == L"5NN" ||
                              word == L"59N" || word == L"5N9";
        }
        const bool continues = trusted && character.word_end == 1;
        // A standalone contest TEST applies only to the very next word.
        afterTest = continues && word == L"TEST";
        const bool nextDe = continues && word == L"DE";
        cq = continues && (word == L"CQ" || word == L"cq" ||
                           (cq && !de && (qualifier || nextDe)) || (vPreamble && nextDe));
        repeatedVs = continues && word.find_first_not_of(L'V') == std::wstring::npos
            ? repeatedVs + word.size() : 0;
        de = nextDe;
        word.clear();
        classifiedCall = classifiedReport = clear = complete = true;
    }

    const auto append = [](std::wstring& label, const DecodedCall& call) {
        if (!label.empty()) label += L' ';
        if (call.cq) label += L"CQ ";
        label += call.word;
    };
    int displayed = 0;
    for (auto call = calls.rbegin(); call != calls.rend(); ++call) {
        if (displayed < 3) { append(channel.allCalls, *call); ++displayed; }
        if (call->clearCopies >= 2) append(channel.verifiedCalls, *call);
    }
}
