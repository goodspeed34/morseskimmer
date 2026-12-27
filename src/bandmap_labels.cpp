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
    L"TEST", L"CONTEST", L"FD", L"SS", L"WW", L"WWA", L"WPX", L"NAQP", L"CWT",
    L"QRP", L"QRS", L"POTA", L"SOTA", L"WWFF", L"SKCC", L"FISTS",
    L"160M", L"80M", L"60M", L"40M", L"30M", L"20M", L"17M", L"15M", L"12M", L"10M", L"6M", L"2M"
};

// Rebuild from one decoder's bounded snapshot. A double space ends an over.
// Don't carry guesses across channels, retunes that discard text, or revisions.
class ContestCq {
public:
    void observe(const std::wstring& word, bool trusted, bool call, bool report, bool explicitCq, int gap) {
        // Some live snapshots classify a single unfinished letter as a report.
        const bool fullReport = trusted && report && word.size() >= 3;
        const bool afterCall = over_ == Over::Call || over_ == Over::BeforeTest;
        // A call immediately followed by a report is being addressed.
        const bool addressed = fullReport && afterCall && overCall_ == candidate_;
        if (++age_ > maxWords || explicitCq || addressed) reset();
        if (fullReport || (trusted && call && word != candidate_)) exchange_ = true;

        // Match whole overs only. In "TU K1ABC 5NN 14" K1ABC may be the
        // next station being worked, not the station holding the frequency.
        if (!trusted) over_ = Over::Other;
        if (gap == 2) {
            if (over_ == Over::Thanks && call) identify(word, false);
            if (trusted && afterCall && word == L"TEST") identify(overCall_, true);
            over_ = Over::Start;
        } else if (over_ == Over::Start && (word == L"TU" || word == L"TNX" || word == L"TKS")) {
            over_ = Over::Thanks;
        } else if (over_ == Over::Start && call) {
            overCall_ = word;
            over_ = Over::Call;
        } else if (call && (over_ == Over::Thanks || (over_ == Over::Call && word == overCall_))) {
            // "TU W1AW TEST" or "W1AW W1AW TEST".
            overCall_ = word;
            over_ = Over::BeforeTest;
        } else {
            over_ = Over::Other;
        }
    }

    bool matches(const std::wstring& call) const { return confirmed_ && candidate_ == call; }

private:
    static constexpr int maxWords = 32;
    enum class Over { Start, Thanks, Call, BeforeTest, Other };
    Over over_ = Over::Start;
    std::wstring overCall_, candidate_;
    int age_ = 0;
    bool confirmed_ = false, exchange_ = false, previousTest_ = false;

    void reset() {
        candidate_.clear();
        age_ = 0;
        confirmed_ = exchange_ = previousTest_ = false;
    }

    void identify(const std::wstring& call, bool test) {
        // Two thanks need an intervening contact. A repeated contest
        // announcement is independent evidence even without an answer.
        if (candidate_ != call) {
            candidate_ = call;
            confirmed_ = false;
        } else if (exchange_ || previousTest_ || test) {
            confirmed_ = true;
        }
        age_ = 0;
        previousTest_ = test;
        exchange_ = false;
    }
};
}

const Channel& ChannelTextCache::read(const morsedec_character* characters, std::size_t count, bool contextualCq) {
    // A decoder can revise classification, confidence or word boundaries
    // without changing the letters. Ordinals distinguish fresh repeats.
    const auto same = [](const morsedec_character& a, const morsedec_character& b) {
        return a.character == b.character && a.word_type == b.word_type && a.low_snr == b.low_snr &&
               a.word_end == b.word_end && a.ordinal == b.ordinal;
    };
    if (contextualCq_ == contextualCq && characters_.size() == count &&
        (!count || std::equal(characters_.begin(), characters_.end(), characters, same))) return parsed_;

    parsed_ = {};
    decodeChannelText(parsed_, characters, count, contextualCq);
    contextualCq_ = contextualCq;
    if (count) characters_.assign(characters, characters + count);
    else characters_.clear();
    return parsed_;
}

void decodeChannelText(Channel& channel, const morsedec_character* characters, std::size_t count, bool contextualCq) {
    auto& calls = channel.decodedCalls;
    ContestCq context;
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
        const bool isCall = classifiedCall && !qualifier && digit != std::wstring::npos && word.size() > digit + 1;
        const bool cqCall = isCall && clear && (cq || vPreamble || afterTest);
        const bool report = classifiedReport || word == L"599" || word == L"5NN" || word == L"59N" || word == L"5N9";
        if (contextualCq) context.observe(word, trusted, isCall, report, cqCall, character.word_end);
        if (isCall) {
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
        } else if (trusted) {
            if (word == L"QRL" || word == L"QRL?") channel.qrl = word;
            channel.report |= report;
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
        if (context.matches(call->word)) call->cq = true;
        if (displayed < 3) { append(channel.allCalls, *call); ++displayed; }
        if (call->clearCopies >= 2) append(channel.verifiedCalls, *call);
    }
}
