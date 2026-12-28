// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "radio.h"
#include "receiver.h"
#include "sdr_console.h"

#include <filesystem>
#include <string>
#include <optional>
#include <unordered_set>
#include <utility>

struct OperatorSettings {
    std::string callsign, name, qth, grid;
};

struct NetworkSettings {
    bool telnet = false, requirePassword = false, cqOnly = true, commands = false, restrictUser = false;
    int port = 7300;
    std::string bindAddress = "127.0.0.1";
    std::string password, commandUser;
    bool spectrum = false;
    std::string spectrumName = "Morse Skimmer", destination = "127.0.0.1";
    int destinationPort = 13064;
    bool tciSpots = false;
    bool reuseTciForSpots = true;
    TciEndpoint tciSpotEndpoint;
};

enum class ValidationLevel { Minimal, Normal, Aggressive, Paranoid };
constexpr int maxCallsignHoldSeconds = 3600;
struct CallsSettings {
    ValidationLevel level = ValidationLevel::Normal;
    std::wstring masterFile;
    bool loggerColors = false;
    int holdSeconds = 60;
    bool contextualCq = defaultContextualCq;
};

struct MiscSettings {
    int region = 1, maxDecoders = decoderCapacity;
    bool cwOnly = false, adaptive = true, disableAnimation = false;
    std::string language = "system";
    DecoderEngine engine = DecoderEngine::Vail;
};

struct AppSettings {
    ReceiverMode mode = ReceiverMode::Audio;
    std::wstring inputName;
    AudioSource audioSource = AudioSource::Recording;
    std::wstring playbackId, playbackApplication;
    int sampleRate = defaultAudioSampleRate;
    RadioSettings radio;
    SdrConsoleSettings sdrConsole;
    SpyServerSettings spyServer;
    SoapySdrSettings soapySdr;
    TciSettings tci;
    int pitch = 600;
    int filterBandwidth = 0;
    bool lowerSideband = false;
    std::int64_t centerHz = 0;
    OperatorSettings operatorInfo;
    NetworkSettings network;
    CallsSettings calls;
    MiscSettings misc;
};

using CallsDatabase = std::unordered_set<std::string>;

std::string normalizeCall(std::string value);
bool plausibleCall(const std::string& call);
CallsDatabase loadMasterCalls(const std::filesystem::path& path);
bool acceptsCall(ValidationLevel level, const std::string& call, int copies, const CallsDatabase& database);
int decoderLimit(MiscSettings settings);
ReceiverBand filterBand(const AppSettings& settings);
ReceiverBand filterBand(const AppSettings& settings, ReceiverBand coverage);
std::optional<std::pair<int, int>> cwDecodeRange(ReceiverBand coverage, std::int64_t rfOrigin,
                                               int direction, MiscSettings settings);
