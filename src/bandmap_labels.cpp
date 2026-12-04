// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver.h"

#include <algorithm>
#include <utility>

void decodeChannelText(Channel& channel, const morsedec_character* characters, std::size_t count) {
    auto& calls = channel.decodedCalls;
    std::wstring word;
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

        if (classifiedCall)
            channel.callsignSpans.push_back({channel.text.size() - character.word_end - word.size(), word.size()});
        const auto digit = word.find_first_of(L"0123456789");
        if (classifiedCall && digit != std::wstring::npos && word.size() > digit + 1) {
            if (clear) {
                if (!channel.callsigns.empty()) channel.callsigns += L' ';
                channel.callsigns += word;
            }
            const auto old = std::find_if(calls.begin(), calls.end(),
                                          [&](const DecodedCall& call) { return call.word == word; });
            if (old == calls.end())
                calls.push_back({word, static_cast<int>(clear), clear && cq, clear && de, clear ? character.ordinal : 0});
            else {
                old->clearCopies += clear;
                old->cq |= clear && cq;
                old->de |= clear && de;
                if (clear) old->lastClearOrdinal = character.ordinal;
                std::rotate(old, old + 1, calls.end());
            }
        } else if (clear && complete) {
            if (word == L"QRL" || word == L"QRL?") channel.qrl = word;
            channel.report |= classifiedReport || word == L"599" || word == L"5NN" ||
                              word == L"59N" || word == L"5N9";
        }
        de = clear && complete && word == L"DE";
        cq = clear && complete && (word == L"CQ" || (cq && de));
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
