// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/receiver.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
constexpr double pi = 3.14159265358979323846;

void require(bool condition, const std::string& error) {
    if (!condition) throw std::runtime_error(error);
}

struct Station {
    std::string text;
    double hz, wpm, amplitude;
    double uneven = 0; // How far a hand strays from the length of each mark and gap.
};

constexpr int dotSteps = 10;

// Standard distributions vary between libc++ and libstdc++. Use the same
// 53-bit samples and Marsaglia polar pairs on every test platform.
double uniform(std::mt19937& random) {
    const double low = random();
    return (low + random() * 0x1p32) * 0x1p-64;
}

std::vector<bool> keying(const std::string& text, double uneven) {
    static const std::map<char, std::string> code{
        {'A', ".-"}, {'B', "-..."}, {'C', "-.-."}, {'D', "-.."}, {'E', "."}, {'K', "-.-"}, {'L', ".-.."},
        {'Q', "--.-"}, {'S', "..."}, {'T', "-"}, {'W', ".--"}, {'X', "-..-"}, {'Y', "-.--"}, {'Z', "--.."},
        {'1', ".----"}, {'3', "...--"}, {'5', "....."}};
    std::vector<bool> steps;
    std::mt19937 random{1};
    const auto add = [&](int dots, bool down) {
        steps.insert(steps.end(), static_cast<std::size_t>(std::lround(dots * dotSteps * (1 - uneven + 2 * uneven * uniform(random)))), down);
    };
    for (const char c : text) {
        if (c == ' ') { add(4, false); continue; }
        for (const char element : code.at(c)) {
            add(element == '-' ? 3 : 1, true);
            add(1, false);
        }
        add(2, false);
    }
    return steps;
}

// Stations sending their text over and over in light noise.
class KeyedCapture final : public DesktopAudioCapture {
public:
    // image: how strongly an unbalanced I/Q receiver mirrors each signal.
    KeyedCapture(const std::vector<Station>& stations, bool iq, int rate, double image = 0)
        : iq_(iq), rate_(rate), image_(image) {
        for (const auto& station : stations) senders_.push_back({station, keying(station.text, station.uneven)});
    }

    void shift(double hz) { offset_ += hz; }
    std::uint64_t framesRead() const { return time_; }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        for (std::size_t n = 0; n < frames; ++n) {
            double x, y, r2;
            do {
                x = 2 * uniform(random_) - 1;
                y = 2 * uniform(random_) - 1;
                r2 = x * x + y * y;
            } while (r2 >= 1 || r2 == 0);
            const double scale = std::sqrt(-2 * std::log(r2) / r2);
            double i = y * scale * 20, q = x * scale * 20;
            for (auto& sender : senders_) {
                const auto step = static_cast<std::size_t>(time_ * sender.station.wpm * dotSteps / 1.2 / rate_);
                const bool down = sender.steps[step % sender.steps.size()];
                sender.level += ((down ? sender.station.amplitude : 0.0) - sender.level) * 250.0 / rate_;
                sender.phase = std::fmod(sender.phase + 2 * pi * (sender.station.hz + offset_) / rate_, 2 * pi);
                i += sender.level * std::cos(sender.phase);
                q += sender.level * std::sin(sender.phase);
            }
            ++time_;
            *output++ = static_cast<std::int16_t>(std::lround(i * (1 + image_)));
            if (iq_) *output++ = static_cast<std::int16_t>(std::lround(q * (1 - image_)));
        }
        return frames;
    }

private:
    struct Sender {
        Station station;
        std::vector<bool> steps;
        double level = 0, phase = 0;
    };
    bool iq_;
    int rate_;
    double image_, offset_ = 0;
    std::uint64_t time_ = 0;
    std::vector<Sender> senders_;
    std::mt19937 random_{1};
};

void run(Receiver& receiver, double seconds, int rate) {
    const int frames = static_cast<int>(seconds * rate);
    const int hop = static_cast<int>(rate * 512LL / 48000);
    for (int done = 0; done < frames; done += 32 * hop) require(receiver.poll(), "Capture failed.");
}

const Channel* near(const std::vector<Channel>& channels, int hz) {
    const auto found = std::find_if(channels.begin(), channels.end(),
                                    [hz](const Channel& c) { return std::abs(c.hz - hz) <= 12; });
    return found == channels.end() ? nullptr : &*found;
}

void requireCall(const std::vector<Channel>& channels, int hz, const std::wstring& call, const std::string& name) {
    const auto* channel = near(channels, hz);
    require(channel, name + ": no decoder at " + std::to_string(hz) + " Hz.");
    require(channel->text.find(call) != std::wstring::npos, name + ": the callsign was not decoded.");
    require(channel->verifiedCalls.find(call) != std::wstring::npos, name + ": the callsign was not verified.");
}

void testAudio(DecoderEngine engine, const std::string& name) {
    for (const int rate : {8000, 44100, 48000}) {
        Receiver receiver;
        receiver.setDecoderEngine(engine);
        receiver.start(-1, ReceiverMode::Audio, {{100, 3000}}, decoderCapacity, AudioSource::Recording, {}, rate,
                       std::make_unique<KeyedCapture>(std::vector<Station>{{"CQ CQ DE K1ABC K1ABC K ", 600, 25, 3000},
                                                                           {"CQ CQ DE W3XYZ W3XYZ K ", 2300, 20, 1500},
                                                                           {"CQ CQ DE L5TA L5TA K ", 1400, 22, 200}},
                                                      false, rate));
        run(receiver, 30, rate);
        const auto channels = receiver.channels();
        requireCall(channels, 600, L"K1ABC", name + " audio");
        requireCall(channels, 2300, L"W3XYZ", name + " audio");
        // Both engines give SNR in 500 Hz.
        const double expected = 10 * std::log10(200.0 * 200 / 2 / (20.0 * 20 * 500 / (rate / 2)));
        const auto* weak = near(channels, 1400);
        require(weak && weak->snr && std::abs(*weak->snr - expected) <= 4, name + " audio: the SNR is wrong, " +
                (weak && weak->snr ? std::to_string(*weak->snr) : "missing") + " for " + std::to_string(expected) + " dB.");
    }
}

void testIq(DecoderEngine engine, const std::string& name) {
    const int rate = 48000;
    const std::pair<int, int> range{-rate / 2, rate / 2};
    auto capture = std::make_unique<KeyedCapture>(
        std::vector<Station>{{"CQ CQ DE K1ABC K1ABC K ", -15000, 25, 3000}, {"CQ CQ DE W3XYZ W3XYZ K ", 7300, 28, 1500}},
        true, rate);
    auto& source = *capture;
    Receiver receiver;
    receiver.setDecoderEngine(engine);
    receiver.start(-1, ReceiverMode::SdrIq, range, decoderCapacity, AudioSource::Recording, {}, rate, std::move(capture));
    run(receiver, 25, rate);
    auto channels = receiver.channels();
    requireCall(channels, -15000, L"K1ABC", name + " I/Q");
    requireCall(channels, 7300, L"W3XYZ", name + " I/Q");
    const auto first = near(channels, -15000)->id, second = near(channels, 7300)->id;
    const auto length = near(channels, 7300)->text.size();

    // Tuning moves the signals and keeps their decoders and text.
    for (int step = 0; step < 5; ++step) {
        source.shift(-333);
        require(receiver.configureDecoder(range, decoderCapacity, -333), name + ": retuning was ignored.");
    }
    run(receiver, 8, rate);
    channels = receiver.channels();
    requireCall(channels, -16665, L"K1ABC", name + " retuned");
    requireCall(channels, 5635, L"W3XYZ", name + " retuned");
    require(near(channels, -16665)->id == first && near(channels, 5635)->id == second,
            name + ": retuning lost a decoder.");
    require(near(channels, 5635)->text.size() > length, name + ": decoding stopped after retuning.");

    const auto isLocked = [&](int hz) {
        channels = receiver.channels();
        const auto* channel = near(channels, hz);
        return channel && (channel->state == MORSEDEC_STATE_LOCKED_DECODING || channel->state == MORSEDEC_STATE_LOCKED_PAUSE);
    };
    require(receiver.pinDecoder(5635) == second && isLocked(5635), name + ": the pin missed its signal.");
    require(receiver.pinDecoder(-16665) == first && isLocked(-16665) && !isLocked(5635), name + ": the pin did not move.");
    require(receiver.pinDecoder(11000) != 0 && isLocked(11000), name + ": an empty frequency could not be pinned.");
    receiver.unpinDecoder();
    require(!isLocked(11000) && !isLocked(-16665), name + ": the pin was not released.");

    // One slot holds one decoder.
    receiver.configureDecoder(range, 1);
    run(receiver, 15, rate);
    require(receiver.channels().size() == 1, name + ": the decoder limit was not applied.");
    receiver.reset();
    require(receiver.channels().empty(), name + ": reset kept old text.");
}

void testVailPassband() {
    constexpr int rate = 48000;
    const std::pair<int, int> range{0, 500};
    auto capture = std::make_unique<KeyedCapture>(
        std::vector<Station>{{"CQ DE K1ABC K1ABC K ", 600, 25, 1500}}, true, rate);
    auto& source = *capture;
    Receiver receiver;
    receiver.setDecoderEngine(DecoderEngine::Vail);
    receiver.start(-1, ReceiverMode::SdrIq, range, decoderCapacity, AudioSource::Recording, {}, rate, std::move(capture));
    run(receiver, 15, rate);
    // The same slice hears 600 Hz the whole time. A display-only filter would
    // immediately reveal an already decoded channel when it moves into range.
    source.shift(-250);
    require(receiver.configureDecoder(range, decoderCapacity, -250), "vail: passband retune was ignored.");
    require(!near(receiver.channels(), 350), "vail: decoded a station outside the passband.");
    run(receiver, 20, rate);
    requireCall(receiver.channels(), 350, L"K1ABC", "vail passband expansion");
}

// What vail lists of these stations in 48 kHz of spectrum.
std::vector<Channel> listed(const std::vector<Station>& stations, double seconds, double image = 0) {
    const int rate = 48000;
    Receiver receiver;
    receiver.setDecoderEngine(DecoderEngine::Vail);
    receiver.start(-1, ReceiverMode::SdrIq, {{-rate / 2, rate / 2}}, decoderCapacity, AudioSource::Recording, {}, rate,
                   std::make_unique<KeyedCapture>(stations, true, rate, image));
    run(receiver, seconds, rate);
    return receiver.channels();
}

// Every station is listed on its own, however weak or uneven, and nothing else is.
void testList() {
    // An amplitude of 2.9 is 0 dB in 500 Hz.
    const std::vector<Station> stations{
        {"CQ CQ DE K1ABC K1ABC K ", -21000, 25, 3}, {"CQ DE W3XYZ W3XYZ K ", -18500, 18, 4, 0.3},
        {"QTC DE L5TA L5TA ", -16000, 30, 5}, {"CQ DE K3ZB K3ZB ", -13000, 15, 3.5, 0.2},
        {"TEXT DE W1ZDX ", -9000, 22, 2000}, {"BK TT DE W5CQ K ", -8600, 20, 6, 0.3},
        {"CQ CQ DE A35K A35K ", -4000, 35, 8}, {"DE C31DX C31DX K ", 2500, 28, 40, 0.3},
        {"CQ TEST DE L1DX ", 6000, 32, 400}, {"DE Z35A Z35A K ", 11000, 12, 4},
        {"CQ DE Y1BA Y1BA ", 15500, 24, 3, 0.2}, {"ALL DE K5TX K ", 20000, 20, 12, 0.35}};
    auto channels = listed(stations, 30);
    std::string missing;
    for (const auto& station : stations)
        if (!near(channels, static_cast<int>(station.hz))) missing += " " + std::to_string(static_cast<int>(station.hz));
    require(missing.empty(), "vail list: these stations are missing:" + missing);
    require(channels.size() == stations.size(), "vail list: it has something that is not a station.");

    channels = listed({{"CQ CQ DE K1ABC K1ABC K ", -9000, 25, 3000}, {"CQ CQ DE W3XYZ W3XYZ K ", 4300, 20, 1500}}, 30, 0.05);
    require(channels.size() == 2 && near(channels, -9000) && near(channels, 4300), "vail list: it has an image.");
    require(listed({}, 30).empty(), "vail list: it has noise.");
}

// Enough simultaneous signals to exercise Vail's parallel SNR and shadow passes.
void testBusyBand() {
    constexpr int rate = 48000;
    std::vector<Station> stations;
    for (int hz = -19500; hz <= 19500; hz += 1000)
        stations.push_back({"CQ DE K1ABC K1ABC K ", static_cast<double>(hz), 25, 200});
    Receiver receiver;
    receiver.setDecoderEngine(DecoderEngine::Vail);
    auto capture = std::make_unique<KeyedCapture>(stations, true, rate);
    const auto& source = *capture;
    receiver.start(-1, ReceiverMode::SdrIq, {{-rate / 2, rate / 2}}, 64, AudioSource::Recording, {}, rate,
                   std::move(capture));
    // Poll faster than real time. When a batch is still decoding, the next
    // poll must be able to resume from the same samples.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (source.framesRead() < 18 * rate) {
        if (!receiver.poll(std::chrono::milliseconds(0))) {
            require(std::chrono::steady_clock::now() < deadline, "vail busy band: decoder stopped accepting samples.");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const auto channels = receiver.channels();
    for (const auto& station : stations) {
        const auto hz = static_cast<int>(station.hz);
        requireCall(channels, hz, L"K1ABC", "vail busy band");
        require(near(channels, hz)->snr.has_value(), "vail busy band: missing SNR at " + std::to_string(hz));
    }
}

// TCI I/Q feeds a wide, busy band continuously. Vail must keep the interface
// poll responsive and honor a small decoder limit without stalling.
void testBusyTciIq() {
    constexpr int rate = 48000;
    std::vector<Station> stations;
    for (int hz = -18000; hz <= 18000; hz += 1500)
        stations.push_back({"CQ DE K1ABC K1ABC K ", static_cast<double>(hz), 25, 200});
    Receiver receiver;
    receiver.setDecoderEngine(DecoderEngine::Vail);
    auto capture = std::make_unique<KeyedCapture>(stations, true, rate);
    const auto& source = *capture;
    receiver.start(-1, ReceiverMode::TciIq, {{-rate / 2, rate / 2}}, 5, AudioSource::Recording, {}, rate,
                   std::move(capture));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (source.framesRead() < 14 * rate) {
        if (!receiver.poll(std::chrono::milliseconds(10))) {
            require(std::chrono::steady_clock::now() < deadline, "vail TCI busy band: decoder stopped progressing.");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const auto channels = receiver.channels();
    require(!channels.empty() && channels.size() <= 5, "vail TCI busy band: wrong channel count.");
    require(std::any_of(channels.begin(), channels.end(), [](const auto& channel) {
        return channel.text.find(L"K1ABC") != std::wstring::npos;
    }), "vail TCI busy band: no channel was decoded.");
}

// What follows a callsign takes nothing from it: neither more text nor silence.
void testAfterCall() {
    requireCall(listed({{"CQ DE K1ABC K1ABC TEXT ALL WX QTC TEXT ALL WX QTC TEXT ALL WX QTC ", 5000, 30, 30}}, 24),
                5000, L"K1ABC", "vail text after a call");
    const auto channels = listed({{"CQ DE K1ABC K1ABC K" + std::string(60, ' '), 5000, 25, 30}}, 17);
    requireCall(channels, 5000, L"K1ABC", "vail silence after a call");
    const auto snr = near(channels, 5000)->snr;
    require(snr.has_value(), "vail silence after a call: missing SNR.");
    require(std::abs(*snr - 20) <= 4, "vail silence after a call: the SNR is wrong, " + std::to_string(*snr) + " for 20 dB.");
}

void testSwitch() {
    Receiver receiver;
    receiver.start(-1, ReceiverMode::Audio, {{100, 3000}}, decoderCapacity, AudioSource::Recording, {}, 48000,
                   std::make_unique<KeyedCapture>(std::vector<Station>{{"CQ DE K1ABC K ", 600, 25, 3000}}, false, 48000));
    for (const auto engine : {DecoderEngine::Morsedec, DecoderEngine::Vail}) {
        const auto generation = receiver.decoderGeneration();
        receiver.setDecoderEngine(engine);
        require(receiver.configureDecoder({{100, 3000}}, decoderCapacity), "The engine change was ignored.");
        require(receiver.decoderGeneration() != generation, "The engine change kept the old decoders.");
        require(!receiver.configureDecoder({{100, 3000}}, decoderCapacity), "An unchanged engine was replaced.");
        run(receiver, 15, 48000);
        const auto channels = receiver.channels();
        const auto* channel = near(channels, 600);
        require(channel && channel->text.find(L"K1ABC") != std::wstring::npos, "Nothing was decoded after an engine change.");
    }
}
}

int main() {
    int failures = 0;
    const auto test = [&](auto&& body) {
        try {
            body();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ++failures;
        }
    };
    for (const auto& [engine, name] : {std::pair{DecoderEngine::Morsedec, "libmorsedec"}, {DecoderEngine::Vail, "vail"}}) {
        test([&, engine = engine, name = name] { testAudio(engine, name); });
        test([&, engine = engine, name = name] { testIq(engine, name); });
    }
    test(testVailPassband);
    test(testList);
    test(testBusyBand);
    test(testBusyTciIq);
    test(testAfterCall);
    test(testSwitch);
    return failures != 0;
}
