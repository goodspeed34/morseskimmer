// SPDX-License-Identifier: GPL-3.0-or-later
//
// One vail engine hears 128 bins (1 kHz) of spectrum. This runs one I/Q front
// end over the whole capture, gives overlapping slices of its spectrum to as
// many engines as the passband needs, and chooses which of their channels to
// list.
#include "decoder.h"

#include <vail.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {
// An engine looks for new signals in these bins of its slice.
constexpr int searchLow = 10, searchHigh = 117;
// Slices overlap by 16 bins (125 Hz) so a signal on a boundary is heard whole.
constexpr int sliceStep = searchHigh - searchLow + 1 - 16;
// The engines decode this many 10.625 ms frames at a time.
constexpr int batchFrames = 8;
constexpr double frameSeconds = 0.010625;
// Match vail-cli's shared hypothesis budget before adapting to processor load.
constexpr int audioEffort = 12500, iqEffort = 16000, iqEffortPerEngine = 360;
constexpr double pitchOrigin = 200, pitchBin = 7.8125; // vail reports slice bins as pitches on this scale.
constexpr int pinRadius = 10;                          // Bins within which a pin takes an existing channel.

constexpr int historyFrames = 512; // 5.4 s of spectrum, for measuring SNR.
constexpr int historyBlock = 8;    // One bin's history is stored in runs of this many frames.
constexpr int historyBlocks = historyFrames / historyBlock;
constexpr int checkFrames = 32;
constexpr int twinBins = 2; // Two engines hear one signal this close together in an overlap.
constexpr int quietFrames = 141; // 1.5 s without new text ends an over.

// A channel is listed once it has text and the engine's log-odds that its keying is Morse reach the first of these, until they
// fall below the second. A clear station has 20 or more, but a weak or unevenly keyed one stays below 0 for much of the time.
constexpr float showConfidence = -20, hideConfidence = -30;
constexpr int showCharacters = 2;
// So do some data signals. But a strong signal leaves less doubt, so both limits rise by up to strongStep between these SNRs.
constexpr float strongStep = 18, weakSnr = 3, strongSnr = 10;
// And data signals come in numbers: FT8 fills 3 kHz. Beyond the first few, each channel this near that has text but hardly is
// Morse raises both by a step.
constexpr float otherConfidence = -10, crowdStep = 6;
constexpr int crowdFew = 3, crowdMost = 5;
constexpr double crowdHz = 1500;

// An image or harmonic has the characters of a station this many times as strong, and has each at the same time: at least half
// of its newest ones. It can outlive the station's channel, so it stays a shadow until it has as many new ones of its own.
constexpr float shadowRatio = 10;
constexpr int shadowCharacters = 24, sameFrames = 4;

struct FreeEngine {
    void operator()(vail_api* api) const { API_Free(api); }
};
struct FreeFrontEnd {
    void operator()(vail_iq* frontEnd) const { vail_iq_free(frontEnd); }
};
using EnginePtr = std::unique_ptr<vail_api, FreeEngine>;

EnginePtr newEngine(double firstHz, double binHz) {
    EnginePtr api(API_New());
    if (!api) throw std::runtime_error("Could not initialize the vail decoder.");
    API_BinGrid(api.get(), firstHz, binHz);
    return api;
}

int toPitch(int bin) { return static_cast<int>(pitchOrigin + std::nearbyint(bin * pitchBin)); }
int fromPitch(int hz) { return static_cast<int>(std::lround((hz - pitchOrigin) / pitchBin)); }
bool locked(int state) { return state == API_STATE_LOCKED_PAUSE || state == API_STATE_LOCKED_DECODING; }

// Runs numbered jobs on background threads. wait() joins in, so it also works with no threads at all.
class Workers {
public:
    explicit Workers(unsigned count) {
        try {
            for (unsigned i = 0; i < count; ++i) threads_.emplace_back([this] { run(); });
        } catch (const std::system_error&) {
            // Carry on with the threads there are.
        }
    }

    ~Workers() {
        wait();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        for (auto& thread : threads_) thread.join();
    }

    void start(int jobs, std::function<void(int)> job) {
        wait();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            job_ = std::move(job);
            jobs_ = jobs;
            next_ = done_ = 0;
            busy_ = threads_.size();
            ++round_;
            pending_ = true;
        }
        wake_.notify_all();
    }

    void wait() {
        if (!pending_) return;
        // Keep the UI thread free while background workers decode; only run
        // the jobs here if no worker thread could be created.
        if (threads_.empty()) work();
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return busy_ == 0; });
        pending_ = false;
    }

    // How long the jobs took that wait() waited for.
    double seconds() const { return std::chrono::duration<double>(finished_ - started_).count(); }

    // With no background threads, wait() itself must run the jobs.
    bool busy() const { return !threads_.empty() && done_.load() < jobs_; }

private:
    using Clock = std::chrono::steady_clock;

    void work() {
        for (int i; (i = next_.fetch_add(1)) < jobs_;) {
            if (i == 0) started_ = Clock::now();
            job_(i);
            if (done_.fetch_add(1) + 1 == jobs_) finished_ = Clock::now();
        }
    }

    void run() {
        unsigned long seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] { return quit_ || round_ != seen; });
                if (quit_) return;
                seen = round_;
            }
            work();
            const std::lock_guard<std::mutex> lock(mutex_);
            if (--busy_ == 0) idle_.notify_one();
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::function<void(int)> job_;
    int jobs_ = 0;
    std::atomic<int> next_{0}, done_{0};
    Clock::time_point started_, finished_;
    std::size_t busy_ = 0;
    unsigned long round_ = 0;
    bool quit_ = false, pending_ = false;
    std::vector<std::thread> threads_;
};

unsigned workerCount() {
    // Leave the UI thread and two more logical processors for painting, input
    // and the rest of the desktop. A wide, busy TCI IQ band can keep every
    // Vail worker busy continuously; using all cores made the window freeze
    // at 100% CPU even when only a few channels were shown.
    const unsigned cores = std::thread::hardware_concurrency();
    return cores > 3 ? std::min(cores - 3, 7u) : 1u;
}

class VailDecoder final : public CwDecoder {
public:
    explicit VailDecoder(const DecoderConfig& config)
        : iq_(config.iq), sampleRate_(config.sampleRate), capacity_(config.capacity), workers_(workerCount()) {
        frontEnd_.reset(vail_iq_new(sampleRate_));
        if (!frontEnd_) throw std::runtime_error("vail does not support the selected sample rate.");
        bins_ = vail_iq_bins(frontEnd_.get());
        binHz_ = vail_iq_bin_hz(frontEnd_.get());
        // Perfectly clean input has no noise floor, and the engine then reads the
        // faintest residue of a signal's keying as more signals. Add noise far
        // below a receiver's own: the levels vail-cli uses, per hertz for audio.
        const double rms = iq_ ? 1e-5 : 1.4e-4 * std::sqrt(sampleRate_ / 8000.0);
        dither_ = static_cast<float>(rms * std::sqrt(3.0) / 2147483648.0);
        const auto size = static_cast<std::size_t>(bins_);
        for (auto* batch : {&batch_, &job_}) {
            batch->power.resize(size * batchFrames);
            batch->bins.resize(2 * size * batchFrames);
        }
        history_.resize(size * historyFrames);
        setRange(config.low, config.high);
        cover();
    }

    bool readyFor(std::size_t frames) const override {
        if (!job_.frames || !workers_.busy()) return true;
        // We can fill the next batch while the last one decodes. Hops vary by
        // one sample, so use the shortest possible length for future hops.
        const auto minHop = static_cast<std::size_t>(sampleRate_ * frameSeconds);
        const auto remaining = vail_iq_hop(frontEnd_.get()) + (batchFrames - batch_.frames - 1) * minHop;
        return input_.size() / 2 + frames < remaining;
    }

    void process(const std::int16_t* samples, std::size_t frames) override {
        while (frames) {
            const auto hop = static_cast<std::size_t>(vail_iq_hop(frontEnd_.get()));
            const auto take = std::min(frames, hop - input_.size() / 2);
            for (std::size_t i = 0; i < take; ++i) {
                // Real audio is complex baseband with Q = 0. Its positive half has the audio's own frequencies.
                input_.push_back(samples[iq_ ? 2 * i : i] / 32768.0f + noise());
                input_.push_back(iq_ ? samples[2 * i + 1] / 32768.0f + noise() : 0.0f);
            }
            samples += iq_ ? 2 * take : take;
            frames -= take;
            if (input_.size() < 2 * hop) return;
            const float* power = vail_iq_process(frontEnd_.get(), input_.data());
            input_.clear();
            const auto at = static_cast<std::ptrdiff_t>(batch_.frames) * bins_;
            std::copy_n(power, bins_, batch_.power.begin() + at);
            std::copy_n(vail_iq_complex(frontEnd_.get()), 2 * bins_, batch_.bins.begin() + 2 * at);
            if (++batch_.frames == batchFrames) runBatch();
        }
    }

    void reset() override {
        workers_.wait();
        job_.frames = batch_.frames = 0;
        std::unique_ptr<vail_iq, FreeFrontEnd> frontEnd(vail_iq_new(sampleRate_));
        if (!frontEnd) throw std::runtime_error("Could not initialize the vail decoder.");
        frontEnd_ = std::move(frontEnd);
        input_.clear();
        tracks_.clear();
        pinned_ = 0;
        engines_.clear();
        frame_ = 0;
        clearHistory();
        cover();
    }

    void retune(double shiftHz, int low, int high) override {
        // Finish everything heard at the old center first.
        runBatch();
        finishBatch();
        input_.clear();
        // Carry the part of a bin, so that many small steps do not add up to an error.
        const double shift = shiftHz + shiftRemainder_;
        const int bins = static_cast<int>(std::lround(shift / binHz_));
        shiftRemainder_ = shift - bins * binHz_;
        for (auto& engine : engines_) engine.start += bins;
        setRange(low, high);
        cover();
        clearHistory();
        collect();
    }

    std::uint64_t pin(int hz) override {
        finishBatch();
        releasePin();
        const int target = toBin(hz);
        const Track* nearest = nullptr;
        for (const auto& track : tracks_)
            if (visible(track) && std::abs(track.bin - target) <= pinRadius &&
                (!nearest || std::abs(track.bin - target) < std::abs(nearest->bin - target))) nearest = &track;
        const int bin = nearest ? nearest->bin : target;
        const Engine* engine = nullptr;
        const auto distance = [bin](const Engine& e) { return std::abs(bin - e.start - (searchLow + searchHigh) / 2); };
        for (const auto& candidate : engines_)
            if (nearest ? candidate.serial == nearest->engine : !engine || distance(candidate) < distance(*engine))
                engine = &candidate;
        if (!engine) return 0;
        API_PitchLock(engine->api.get(), toPitch(std::clamp(bin - engine->start, searchLow, searchHigh)));
        pinned_ = engine->serial;
        collect();
        for (const auto& track : tracks_)
            if (locked(track.state)) return track.key();
        return 0;
    }

    void unpin() override {
        if (!pinned_) return;
        finishBatch();
        releasePin();
        collect();
    }

    void visitChannels(const Visitor& visit) const override {
        std::vector<const Track*> shown;
        for (const auto& track : tracks_)
            if (locked(track.state) || (visible(track) && inRange(track.bin) && !hasOlderTwin(track))) shown.push_back(&track);
        // The channels already on screen keep their places when there are more than the limit.
        std::sort(shown.begin(), shown.end(), [](const Track* a, const Track* b) {
            return std::make_tuple(!locked(a->state), a->shownSince, a->key()) <
                   std::make_tuple(!locked(b->state), b->shownSince, b->key());
        });
        if (shown.size() > static_cast<std::size_t>(capacity_)) shown.resize(capacity_);
        std::vector<morsedec_character> characters;
        for (const auto* track : shown) {
            translate(*track, characters);
            morsedec_channel channel{};
            channel.id = track->key();
            channel.state = static_cast<morsedec_state>(track->state);
            channel.frequency = static_cast<float>(toHz(track->bin));
            channel.snr = track->snr ? static_cast<float>(*track->snr) : std::numeric_limits<float>::quiet_NaN();
            channel.wpm = static_cast<float>(track->wpm);
            channel.character_count = characters.size();
            visit(channel, characters.data(), characters.size());
        }
    }

private:
    struct Engine {
        EnginePtr api;
        std::uint32_t serial;
        int start; // First bin of its slice.
        int grid;  // ... when it was made, which is where the engine believes its bins are.
        long born; // The frame before its first.
    };

    struct Batch {
        std::vector<float> power, bins; // By frame: each bin's power, and its real and imaginary parts.
        int frames = 0;
    };

    struct Letter {
        std::uint8_t ch;
        bool unsure;
        int wordType;
        long frame; // In which it ended.
    };

    struct Track {
        std::uint32_t engine;
        int id; // Unique within one engine.
        long born;
        int bin = 0, wpm = 0, state = API_STATE_NONE;
        std::optional<int> snr{};
        float confidence = 0, level = 0;
        bool shown = false, shadow = false, seen = false;
        long shownSince = 0, shadowed = 0, changed = 0, dropped = 0;
        std::vector<Letter> text{};

        std::uint64_t key() const { return static_cast<std::uint64_t>(engine) << 32 | static_cast<std::uint32_t>(id); }
    };

    int toBin(double hz) const { return static_cast<int>(std::floor(hz / binHz_ + 0.5)) + bins_ / 2; }
    double toHz(int bin) const { return (bin - bins_ / 2) * binHz_; }
    static bool visible(const Track& track) { return track.shown && !track.shadow; }
    bool quiet(const Track& track) const { return frame_ - track.changed >= quietFrames; }
    bool inRange(int bin) const {
        const auto hz = std::lround(toHz(bin));
        return hz >= low_ && hz < high_;
    }

    float noise() {
        random_ ^= random_ << 13;
        random_ ^= random_ >> 17;
        random_ ^= random_ << 5;
        return (static_cast<float>(random_) - 2147483648.0f) * dither_;
    }

    void setRange(int low, int high) {
        low_ = low;
        high_ = high;
        const int last = bins_ - (VAIL_N_BINS - searchHigh);
        lowBin_ = std::clamp(toBin(low), searchLow, last);
        highBin_ = std::clamp(toBin(high), lowBin_, last);
    }

    // Keep the engines that cover the passband with the fewest slices, and add new ones in the gaps.
    void cover() {
        const int lastStart = bins_ - VAIL_N_BINS;
        std::vector<Engine> chosen;
        while (chosen.empty() || chosen.back().start + searchHigh < highBin_) {
            const int previous = chosen.empty() ? -1 : chosen.back().start;
            const int start = chosen.empty() ? lowBin_ - searchLow : std::min(previous + sliceStep, lastStart);
            auto best = engines_.end();
            for (auto engine = engines_.begin(); engine != engines_.end(); ++engine)
                if (engine->api && engine->start > previous && engine->start >= 0 && engine->start <= start &&
                    engine->start + searchHigh >= start + searchLow &&
                    (best == engines_.end() || engine->start > best->start)) best = engine;
            if (best != engines_.end()) chosen.push_back(std::move(*best));
            else chosen.push_back({newEngine((start - bins_ / 2) * binHz_, binHz_), ++lastSerial_, start, start, frame_});
        }
        engines_ = std::move(chosen);
        instances_.clear();
        for (const auto& engine : engines_) {
            // Keep the full spectrum for noise estimation. Reused slices may
            // have moved across either edge of the passband during a retune.
            std::array<std::uint8_t, VAIL_N_BINS> excluded;
            for (int bin = 0; bin < VAIL_N_BINS; ++bin)
                excluded[bin] = !inRange(engine.start + bin);
            API_Exclude(engine.api.get(), excluded.data());
            instances_.push_back(engine.api.get());
        }
        effort_ = effort_ ? std::clamp(effort_, fullEffort() / 16, fullEffort()) : fullEffort();
    }

    void clearHistory() {
        historyStart_ = frame_;
    }

    float* historyAt(long frame, int bin) {
        const auto block = static_cast<std::size_t>(frame / historyBlock % historyBlocks);
        return history_.data() + (block * bins_ + bin) * historyBlock + frame % historyBlock;
    }

    // Hands the waiting spectra to the engines. They decode while the next batch is made.
    void runBatch() {
        finishBatch();
        if (!batch_.frames) return;
        for (int f = 0; f < batch_.frames; ++f) {
            const float* power = batch_.power.data() + static_cast<std::size_t>(f) * bins_;
            float* history = historyAt(frame_ + 1 + f, 0);
            for (int bin = 0; bin < bins_; ++bin) history[static_cast<std::size_t>(bin) * historyBlock] = power[bin];
        }
        std::swap(batch_, job_);
        batch_.frames = 0;
        vail_share_effort(instances_.data(), static_cast<int>(instances_.size()), effort_);
        workers_.start(static_cast<int>(engines_.size()), [this](int i) { feed(engines_[i]); });
    }

    void feed(const Engine& engine) const {
        std::array<float, 2 * VAIL_N_BINS> turned;
        for (int f = 0; f < job_.frames; ++f) {
            const auto at = static_cast<std::ptrdiff_t>(f) * bins_;
            // The strongest signal beside the slice, whose key clicks the engine then does not take for signals.
            const auto power = job_.power.begin() + at;
            const int end = engine.start + VAIL_N_BINS;
            float outside = 0;
            for (int bin = std::max(0, engine.start - VAIL_OUTSIDE_BINS); bin < engine.start; ++bin)
                outside = std::max(outside, power[bin]);
            for (int bin = end; bin < std::min(bins_, end + VAIL_OUTSIDE_BINS); ++bin)
                outside = std::max(outside, power[bin]);
            const float* bins = job_.bins.data() + 2 * (at + engine.start);
            if (engine.start != engine.grid) {
                // The engine follows each carrier's phase and was told how fast each bin turns. Since it was moved, all
                // of its bins turn faster by the same amount.
                const double turns = (engine.start - engine.grid) * binHz_ * frameSeconds * static_cast<double>(frame_ + 1 + f);
                const double angle = -2 * 3.14159265358979323846 * (turns - std::floor(turns));
                const auto re = static_cast<float>(std::cos(angle)), im = static_cast<float>(std::sin(angle));
                for (int bin = 0; bin < VAIL_N_BINS; ++bin) {
                    turned[2 * bin] = bins[2 * bin] * re - bins[2 * bin + 1] * im;
                    turned[2 * bin + 1] = bins[2 * bin] * im + bins[2 * bin + 1] * re;
                }
                bins = turned.data();
            }
            API_FeedBins(engine.api.get(), bins, outside);
        }
    }

    void finishBatch() {
        if (!job_.frames) return;
        workers_.wait();
        // On a computer that cannot keep up, copy the weakest signals a little worse instead of falling behind.
        const double busy = workers_.seconds() / (job_.frames * frameSeconds);
        if (busy > 0.7) effort_ = std::max(effort_ * 3 / 4, fullEffort() / 16);
        else if (busy < 0.4) effort_ = std::min(effort_ + fullEffort() / 64, fullEffort());
        const long previous = frame_;
        frame_ += std::exchange(job_.frames, 0);
        collect();
        if (frame_ / checkFrames != previous / checkFrames) checkTracks();
    }

    int fullEffort() const {
        return iq_ ? std::max(iqEffort, iqEffortPerEngine * static_cast<int>(engines_.size())) : audioEffort;
    }

    void releasePin() {
        const auto serial = std::exchange(pinned_, 0);
        for (const auto& engine : engines_)
            // API_PitchLock releases the pin when the current channel has one.
            if (engine.serial == serial && locked(API_State(engine.api.get()))) API_PitchLock(engine.api.get(), 0);
    }

    // Copies what the engines have now. They must be idle.
    void collect() {
        for (auto& track : tracks_) track.seen = false;
        for (const auto& engine : engines_) {
            const auto* api = engine.api.get();
            const int count = vail_channel_count_all(api);
            for (int i = 0; i < count; ++i) {
                char unused[4];
                int pitch = 0, id = 0, wpm = 0, state = 0;
                float confidence = 0;
                vail_channel_text(api, i, unused, sizeof unused, &pitch, &id);
                vail_channel_stats(api, i, nullptr, &wpm, &state);
                vail_channel_confidence(api, i, &confidence);
                const int bin = engine.start + fromPitch(pitch);
                readText(engine, i);
                auto track = std::find_if(tracks_.begin(), tracks_.end(), [&](const Track& t) {
                    return t.id == id && t.engine == engine.serial;
                });
                if (track == tracks_.end()) {
                    if (text_.empty() && !locked(state)) continue; // Still learning the sender's timing.
                    track = tracks_.insert(tracks_.end(), Track{engine.serial, id, frame_});
                }
                track->seen = true;
                track->bin = bin;
                track->wpm = wpm;
                track->state = state;
                track->confidence = confidence;
                const long dropped = vail_channel_dropped(api, i);
                if (dropped != track->dropped ||
                    !std::equal(track->text.begin(), track->text.end(), text_.begin(), text_.end(),
                                [](const Letter& a, const Letter& b) { return a.ch == b.ch; }))
                    track->changed = frame_;
                track->dropped = dropped;
                track->text.assign(text_.begin(), text_.end()); // Word classes can change while the letters do not.
            }
        }
        tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(), [](const Track& t) { return !t.seen; }),
                      tracks_.end());
        listTracks();
    }

    void readText(const Engine& engine, int channel) {
        int length;
        for (;;) {
            const int capacity = static_cast<int>(records_.size());
            length = std::max(0, vail_channel_chars(engine.api.get(), channel, records_.data(), capacity));
            if (length < capacity - 3) break;
            records_.resize(records_.size() * 2);
            places_.resize(records_.size());
        }
        vail_channel_places(engine.api.get(), channel, places_.data(), static_cast<int>(places_.size()));
        text_.clear();
        for (int i = 0; i < length; ++i) {
            // The engine classes only its newest characters. When it gets into a word there, just the first letters keep the
            // class of the whole.
            const bool inside = i > 0 && records_[i].ch != ' ' && records_[i - 1].ch != ' ';
            text_.push_back({records_[i].ch, records_[i].lowSnr != 0, inside ? text_.back().wordType : records_[i].wordType,
                             engine.born + places_[i].frame});
        }
    }

    static bool hasEnoughText(const Track& track) {
        int count = 0;
        for (const auto& letter : track.text)
            if (letter.ch != ' ' && ++count >= showCharacters) return true;
        return false;
    }

    // From 0 for a weak signal to 1 for a strong one.
    static float strength(const Track& track) {
        return std::clamp((static_cast<float>(track.snr.value_or(0)) - weakSnr) / (strongSnr - weakSnr), 0.0f, 1.0f);
    }

    // Decides which channels are keyed like Morse.
    void listTracks() {
        const auto isOther = [](const Track& track) {
            return track.confidence < otherConfidence && hasEnoughText(track);
        };
        std::vector<int> others;
        for (const auto& track : tracks_)
            if (isOther(track)) others.push_back(track.bin);
        std::sort(others.begin(), others.end());
        const int near = static_cast<int>(crowdHz / binHz_);
        bool added = false;
        for (auto& track : tracks_) {
            const auto first = std::lower_bound(others.begin(), others.end(), track.bin - near);
            const auto last = std::upper_bound(first, others.end(), track.bin + near);
            const auto crowd = static_cast<int>(last - first) - isOther(track);
            const float raised = crowdStep * static_cast<float>(std::clamp(crowd - crowdFew, 0, crowdMost));
            const auto reaches = [&](float limit) { return track.confidence >= limit + raised + strongStep * strength(track); };
            if (track.shown) {
                track.shown = reaches(hideConfidence);
            } else if (!quiet(track) && track.confidence >= showConfidence + raised && hasEnoughText(track)) {
                measureSnr(track);
                if (!reaches(showConfidence)) continue;
                track.shown = added = true;
                track.shownSince = frame_;
            }
        }
        if (added) findShadows();
    }

    // Between batches the engines are idle and the track list and spectrum history are stable.
    // Finish each pass before the next one reads its results.
    template<class Action>
    void forTracks(Action action) {
        if (tracks_.size() < 32) {
            for (auto& track : tracks_) action(track);
            return;
        }
        workers_.start(static_cast<int>(tracks_.size()), [this, action](int i) { action(tracks_[i]); });
        workers_.wait();
    }

    void findShadows() {
        // Compare levels and text only. Each job owns its track's shadow state.
        forTracks([this](Track& track) {
            if (track.shown && std::any_of(tracks_.begin(), tracks_.end(), [&](const Track& other) {
                    return other.shown && other.level > shadowRatio * track.level && sharesText(track, other);
                })) {
                track.shadow = true;
                track.shadowed = frame_;
            } else if (track.shadow) {
                const auto own = std::count_if(track.text.begin(), track.text.end(), [&](const Letter& letter) {
                    return letter.ch != ' ' && letter.frame > track.shadowed;
                });
                track.shadow = 2 * own < shadowCharacters;
            }
        });
    }

    // Whether most of the newest characters of one channel are in the other's text too, at the same time.
    static bool sharesText(const Track& track, const Track& other) {
        int characters = 0, shared = 0;
        auto begin = other.text.rbegin();
        for (auto mine = track.text.rbegin(); mine != track.text.rend() && characters < shadowCharacters; ++mine) {
            if (mine->ch == ' ') continue;
            ++characters;
            while (begin != other.text.rend() && begin->frame > mine->frame + sameFrames) ++begin;
            for (auto theirs = begin; theirs != other.text.rend() && theirs->frame >= mine->frame - sameFrames; ++theirs) {
                if (theirs->ch != mine->ch) continue;
                ++shared;
                break;
            }
        }
        return characters >= showCharacters && 2 * shared >= characters;
    }

    bool hasOlderTwin(const Track& track) const {
        return std::any_of(tracks_.begin(), tracks_.end(), [&](const Track& other) {
            if (other.engine == track.engine || std::abs(other.bin - track.bin) > twinBins) return false;
            if (locked(other.state)) return true;
            return visible(other) && std::make_pair(other.born, other.key()) < std::make_pair(track.born, track.key());
        });
    }

    void translate(const Track& track, std::vector<morsedec_character>& out) const {
        out.clear();
        auto ordinal = static_cast<std::uint64_t>(track.dropped);
        for (const auto& record : track.text) {
            if (record.ch == ' ') {
                if (!out.empty() && out.back().word_end < 2) ++out.back().word_end;
                continue;
            }
            morsedec_character character{};
            character.character = record.ch;
            character.word_type = static_cast<morsedec_word_type>(record.wordType);
            character.ordinal = ++ordinal;
            character.low_snr = record.unsure;
            out.push_back(character);
        }
        // The class of the newest word is a guess until another word follows it or the over ends:
        // the engine takes most words it has only begun for callsigns.
        if (out.empty() || out.back().word_end == 2 || quiet(track)) return;
        auto character = out.rbegin();
        do character++->word_type = MORSEDEC_WORD_PROVISIONAL;
        while (character != out.rend() && !character->word_end);
    }

    // Spots give SNR in 500 Hz, which is not the scale of vail's own figure. Measure it from the spectrum. Not while the
    // station is quiet: then this finds the peaks of the noise.
    void measureSnr(Track& track) {
        const int bin = std::clamp(track.bin, 1, bins_ - 2);
        std::array<float, historyFrames> levels;
        float peak = 0;
        for (int i = 0; i < historyFrames; ++i) {
            const long frame = frame_ - historyFrames + 1 + i;
            levels[i] = 0;
            if (frame <= historyStart_) continue;
            const float* power = historyAt(frame, bin - 1);
            levels[i] = std::max({power[0], power[historyBlock], power[2 * historyBlock]});
            peak = std::max(peak, levels[i]);
        }
        // The key is down where the level is well clear of the noise. That is measured on both sides, and the
        // quieter one counts, in case another station is on the other.
        const float median = std::min(medianPower(track.bin - 20), medianPower(track.bin + 12));
        const float on = std::max(median * 8, peak / 100);
        const auto end = std::partition(levels.begin(), levels.end(), [on](float level) { return level > on; });
        const auto count = end - levels.begin();
        if (count < 6) return;
        const auto signal = levels.begin() + count * 3 / 4; // Above the slopes of the marks.
        std::nth_element(levels.begin(), signal, end);
        track.level = *signal;
        const double noise = median / std::log(2.0); // Its power is exponentially distributed.
        if (noise <= 0 || *signal <= noise) return;
        constexpr double bandwidthDb = 12.2; // 500 Hz over the front end's 30 Hz noise bandwidth.
        track.snr = static_cast<int>(std::lround(10 * std::log10(*signal / noise - 1) - bandwidthDb));
    }

    // Over the history, in nine bins from this one.
    float medianPower(int first) {
        constexpr int width = 9, stride = 5;
        first = std::clamp(first, 0, bins_ - width);
        std::array<float, ((historyFrames + stride - 1) / stride) * width> powers;
        auto end = powers.begin();
        for (long frame = std::max(historyStart_ + 1, frame_ - historyFrames + 1); frame <= frame_; frame += stride) {
            const float* power = historyAt(frame, first);
            for (int i = 0; i < width; ++i) *end++ = power[i * historyBlock];
        }
        if (end == powers.begin()) return 0;
        const auto median = powers.begin() + (end - powers.begin()) / 2;
        std::nth_element(powers.begin(), median, end);
        return *median;
    }

    void checkTracks() {
        forTracks([this](Track& track) {
            if ((track.shown || locked(track.state)) && !quiet(track)) measureSnr(track);
        });
        findShadows();
    }

    bool iq_;
    int sampleRate_, capacity_;
    int bins_ = 0;
    double binHz_ = 0, shiftRemainder_ = 0;
    int low_ = 0, high_ = 0, lowBin_ = 0, highBin_ = 0;
    std::unique_ptr<vail_iq, FreeFrontEnd> frontEnd_;
    std::vector<Engine> engines_;
    std::vector<vail_api*> instances_; // The same, as vail_share_effort takes them.
    std::uint32_t lastSerial_ = 0, pinned_ = 0;
    std::uint32_t random_ = 2463534242u;
    float dither_ = 0;
    int effort_ = 0;
    std::vector<float> input_, history_;
    Batch batch_, job_; // The spectra being made, and the ones the engines are decoding.
    long frame_ = 0, historyStart_ = 0; // Frames the engines have decoded.
    std::vector<Track> tracks_;
    std::vector<vail_char> records_ = std::vector<vail_char>(2048);
    std::vector<vail_place> places_ = std::vector<vail_place>(2048);
    std::vector<Letter> text_;
    Workers workers_; // Last, so that its threads stop before what they use goes away.
};
}

std::unique_ptr<CwDecoder> makeVailDecoder(const DecoderConfig& config) {
    return std::make_unique<VailDecoder>(config);
}
