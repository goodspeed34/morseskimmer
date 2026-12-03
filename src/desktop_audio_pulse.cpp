// SPDX-License-Identifier: GPL-3.0-or-later
#include "desktop_audio.h"

#include <pulse/pulseaudio.h>
#include <wx/string.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <stdexcept>

namespace {
class PulseConnection {
public:
    PulseConnection() {
        if (!loop_) throw std::runtime_error("Could not create the PulseAudio event loop.");
        context_.reset(pa_context_new(pa_mainloop_get_api(loop_.get()), "Morse Skimmer"));
        if (!context_) throw std::runtime_error("Could not create the PulseAudio connection.");
        constexpr auto error = "Could not connect to PulseAudio or PipeWire desktop audio";
        if (pa_context_connect(get(), nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0) fail(error);
        waitFor([&] { return pa_context_get_state(get()) == PA_CONTEXT_READY; }, error);
    }

    pa_context* get() const { return context_.get(); }

    [[noreturn]] void fail(const char* message) const {
        throw std::runtime_error(std::string(message) + ": " + pa_strerror(pa_context_errno(get())) + ".");
    }

    template <typename Ready>
    void waitFor(Ready ready, const char* error) {
        using namespace std::chrono;
        const auto deadline = steady_clock::now() + seconds(2);
        while (!ready()) {
            if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(get()))) fail(error);
            const auto remaining = ceil<microseconds>(deadline - steady_clock::now()).count();
            if (remaining <= 0) throw std::runtime_error(std::string(error) + ": timed out.");
            if (pa_mainloop_prepare(loop_.get(), static_cast<int>(remaining)) < 0 ||
                pa_mainloop_poll(loop_.get()) < 0 || pa_mainloop_dispatch(loop_.get()) < 0)
                fail(error);
        }
    }

    void complete(pa_operation* request, const char* error) {
        const auto cancel = [](pa_operation* op) {
            pa_operation_cancel(op);
            pa_operation_unref(op);
        };
        const std::unique_ptr<pa_operation, decltype(cancel)> operation(request, cancel);
        if (!operation) fail(error);
        waitFor([&] { return pa_operation_get_state(request) != PA_OPERATION_RUNNING; }, error);
        if (pa_operation_get_state(request) != PA_OPERATION_DONE) fail(error);
    }

    void poll() {
        if (pa_mainloop_iterate(loop_.get(), 0, nullptr) < 0 || pa_context_get_state(get()) != PA_CONTEXT_READY)
            fail("The desktop audio connection became unavailable");
    }

private:
    static void disconnect(pa_context* context) {
        pa_context_disconnect(context);
        pa_context_unref(context);
    }

    std::unique_ptr<pa_mainloop, decltype(&pa_mainloop_free)> loop_{pa_mainloop_new(), pa_mainloop_free};
    std::unique_ptr<pa_context, decltype(&disconnect)> context_{nullptr, disconnect};
};

struct Sink {
    std::string name;
    std::string label;
    std::string monitor;
    pa_channel_map channelMap;
    uint32_t index;
};

struct SinkQuery {
    std::vector<Sink> sinks;
    std::exception_ptr error;
    bool complete = false;

    static void receive(pa_context*, const pa_sink_info* info, int end, void* data) {
        auto& query = *static_cast<SinkQuery*>(data);
        if (end) {
            query.complete = end > 0;
        } else if (!query.error && info && info->name && info->monitor_source_name && *info->monitor_source_name) {
            try {
                query.sinks.push_back({info->name, info->description ? info->description : info->name,
                                       info->monitor_source_name, info->channel_map, info->index});
            } catch (...) {
                query.error = std::current_exception();
            }
        }
    }
};

std::string defaultSink(PulseConnection& pulse) {
    struct Result {
        std::string name;
        std::exception_ptr error;
    } result;
    const auto receive = [](pa_context*, const pa_server_info* info, void* data) {
        auto& result = *static_cast<Result*>(data);
        try {
            if (info && info->default_sink_name) result.name = info->default_sink_name;
        } catch (...) {
            result.error = std::current_exception();
        }
    };
    pulse.complete(pa_context_get_server_info(pulse.get(), receive, &result),
                   "Could not find the default playback device");
    if (result.error) std::rethrow_exception(result.error);
    if (result.name.empty()) throw std::runtime_error("No default playback device is available.");
    return result.name;
}

class PulseLoopback final : public DesktopAudioCapture {
public:
    PulseLoopback(const std::wstring& id, int rate, int channels) : channels_(channels) {
        const auto name = id.empty() ? defaultSink(pulse_) : wxString(id).ToStdString(wxConvUTF8);
        constexpr auto unavailable = "The playback device or its monitor is unavailable";
        SinkQuery query;
        pulse_.complete(pa_context_get_sink_info_by_name(pulse_.get(), name.c_str(), SinkQuery::receive, &query),
                        unavailable);
        if (query.error) std::rethrow_exception(query.error);
        if (!query.complete) pulse_.fail(unavailable);
        if (query.sinks.empty()) throw std::runtime_error(std::string(unavailable) + ".");
        const auto& sink = query.sinks.front();
        sinkIndex_ = sink.index;
        if (channels == 2 && sink.channelMap.channels != 2)
            throw std::runtime_error("SDR I/Q (IF) loopback requires a stereo playback device carrying I and Q.");

        const pa_sample_spec format{PA_SAMPLE_S16NE, static_cast<uint32_t>(rate), static_cast<uint8_t>(channels)};
        constexpr auto streamError = "Could not start desktop audio capture";
        pa_context_set_subscribe_callback(pulse_.get(), onSinkEvent, this);
        bool subscribed = false;
        const auto subscriptionResult = [](pa_context*, int success, void* data) {
            *static_cast<bool*>(data) = success != 0;
        };
        pulse_.complete(pa_context_subscribe(pulse_.get(), PA_SUBSCRIPTION_MASK_SINK,
                                             subscriptionResult, &subscribed), streamError);
        if (!subscribed) pulse_.fail(streamError);

        const auto* channelMap = channels == 2 ? &sink.channelMap : nullptr;
        stream_.reset(pa_stream_new(pulse_.get(), "Desktop playback capture", &format, channelMap));
        if (!stream_) pulse_.fail(streamError);

        pa_buffer_attr buffer{};
        buffer.maxlength = static_cast<uint32_t>(pa_usec_to_bytes(250'000, &format));
        buffer.fragsize = static_cast<uint32_t>(pa_usec_to_bytes(20'000, &format));
        auto flags = static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE);
        if (channels == 2) {
            // I/Q uses channel order directly and must preserve the two components.
            flags = static_cast<pa_stream_flags_t>(flags | PA_STREAM_NO_REMAP_CHANNELS | PA_STREAM_NO_REMIX_CHANNELS);
        }
        if (pa_stream_connect_record(stream_.get(), sink.monitor.c_str(), &buffer, flags) < 0)
            pulse_.fail(streamError);
        pulse_.waitFor([&] {
            const auto state = pa_stream_get_state(stream_.get());
            if (!PA_STREAM_IS_GOOD(state)) pulse_.fail(streamError);
            return state == PA_STREAM_READY;
        }, streamError);
        const auto* device = pa_stream_get_device_name(stream_.get());
        if (sinkRemoved_ || !device || sink.monitor != device)
            throw std::runtime_error("The audio server could not select the playback monitor.");
        monitor_ = sink.monitor;
    }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        pulse_.poll();
        if (sinkRemoved_ || pa_stream_get_state(stream_.get()) != PA_STREAM_READY)
            throw std::runtime_error("The playback monitor became unavailable.");
        const auto* device = pa_stream_get_device_name(stream_.get());
        if (!device || monitor_ != device)
            throw std::runtime_error("The desktop audio stream moved away from the selected playback device.");
        if (!frames) return 0;

        const auto frameBytes = channels_ * sizeof(std::int16_t);
        if (!remaining_) {
            const void* data = nullptr;
            if (pa_stream_peek(stream_.get(), &data, &remaining_) < 0)
                pulse_.fail("Could not read desktop audio");
            if (!remaining_) return 0;
            if (remaining_ % frameBytes) throw std::runtime_error("Incomplete desktop audio frame.");
            fragment_ = static_cast<const unsigned char*>(data);
        }

        const auto count = std::min(frames, remaining_ / frameBytes);
        const auto bytes = count * frameBytes;
        if (fragment_) {
            std::memcpy(output, fragment_, bytes);
            fragment_ += bytes;
        } else {
            // A nonempty PulseAudio hole represents missing samples on the audio timeline.
            std::fill_n(output, count * channels_, 0);
        }
        remaining_ -= bytes;
        if (!remaining_ && pa_stream_drop(stream_.get()) < 0) pulse_.fail("Could not release desktop audio");
        return count;
    }

private:
    static void onSinkEvent(pa_context*, pa_subscription_event_type_t event, uint32_t index, void* data) {
        auto& capture = *static_cast<PulseLoopback*>(data);
        if (index == capture.sinkIndex_ && (event & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE)
            capture.sinkRemoved_ = true;
    }

    PulseConnection pulse_;
    std::unique_ptr<pa_stream, decltype(&pa_stream_unref)> stream_{nullptr, pa_stream_unref};
    const std::size_t channels_;
    std::string monitor_;
    uint32_t sinkIndex_ = PA_INVALID_INDEX;
    bool sinkRemoved_ = false;
    const unsigned char* fragment_ = nullptr;
    std::size_t remaining_ = 0;
};
}

bool desktopAudioAvailable() { return true; }

std::vector<PlaybackDevice> desktopAudioOutputs() {
    PulseConnection pulse;
    SinkQuery query;
    constexpr auto error = "Could not list playback devices";
    pulse.complete(pa_context_get_sink_info_list(pulse.get(), SinkQuery::receive, &query), error);
    if (query.error) std::rethrow_exception(query.error);
    if (!query.complete) pulse.fail(error);
    std::vector<PlaybackDevice> outputs;
    outputs.reserve(query.sinks.size());
    for (const auto& sink : query.sinks) {
        outputs.push_back({wxString::FromUTF8(sink.name).ToStdWstring(),
                           wxString::FromUTF8(sink.label).ToStdWstring()});
    }
    return outputs;
}

std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring& id, int rate, int channels) {
    return std::make_unique<PulseLoopback>(id, rate, channels);
}
