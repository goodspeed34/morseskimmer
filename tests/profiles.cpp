// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/profiles.h"
#include "../src/settings.h"
#include <wx/init.h>
#include <wx/utils.h>

#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void exerciseDecoderLimit() {
    MiscSettings settings;
    settings.adaptive = false;
    settings.maxDecoders = 256;
    check(decoderLimit(settings) == 256, "Fixed decoder limit is still capped at 128");
    settings.maxDecoders = 0;
    check(decoderLimit(settings) == 1, "Decoder limit must remain positive");

    settings.adaptive = true;
    settings.maxDecoders = std::numeric_limits<int>::max();
    const auto cores = std::max(1u, std::thread::hardware_concurrency());
    constexpr auto maxInt = std::numeric_limits<int>::max();
    const int expected = cores > static_cast<unsigned>(maxInt) / 8u
                             ? maxInt : static_cast<int>(cores * 8u);
    check(decoderLimit(settings) == expected, "Adaptive decoder limit ignores available CPUs");
}

template<class Error = std::runtime_error, class F> void rejects(F action) {
    try { action(); }
    catch (const Error&) { return; }
    throw std::runtime_error("Operation should have failed.");
}

void exercise(const fs::path& root) {
    const auto data = root / "data";
    fs::create_directory(data);
    std::ofstream(root / "settings.ini") << "[Receiver]\nMode=4\n[Network]\nPort=7300\n";
    std::ofstream(data / "Master.dta") << "shared";
    ProfileStore store(root, data), other(root, data);
    auto active = store.open("default");
    check(active.config->ReadLong("/Receiver/Mode", 0) == 4, "Lost existing settings");
    auto& c = *active.config;
    c.Write("/Network/Telnet", true);
    c.Write("/Network/Commands", true);
    c.Write("/Network/Spectrum", true);
    c.Write("/Network/TCISpots", true);
    c.Write("/Network/Password", "secret");
    c.Write("/TCI/Receiver", 1L);
    c.Write("/Radio/Host", "localhost");
    c.Write("/Windows/Main/x", 345L);
    c.Write("/View/Bandmap", false);
    c.Write("/Waterfall/Contrast", 83L);
    check(store.save(active), "Could not save");
    check(other.list().front().busy, "Missing busy state");
    rejects<ProfileBusy>([&] { other.open("default"); });
    rejects([&] { store.remove(active.profile); });
    rejects([&] { store.create("  "); });
    rejects([&] { store.create("deFaUlt"); });
    rejects([&] { store.create("bad\nname"); });
    rejects([&] { store.open("../"); });

    auto copy = other.create(wxString::FromUTF8("  电台 A & B  "), "default");
    check(copy.name == wxString::FromUTF8("电台 A & B"), "Lost Unicode profile name");
    check(copy.port > 7300 && copy.listener > 50051, "Did not allocate separate local ports");
    auto second = store.create("RX2");
    check(second.port > copy.port && second.listener > copy.listener, "Duplicate port allocation");
    rejects([&] { other.create(" rx2 "); });
    {
        auto owner = other.open(copy.id);
        auto& conf = *owner.config;
        check(conf.ReadLong("/TCI/Receiver", 0) == 1 && conf.Read("/Radio/Host", "") == "localhost" &&
              conf.ReadLong("/Waterfall/Contrast", 0) == 83 && !conf.ReadBool("/View/Bandmap", true),
              "Clone lost settings");
        check(!conf.HasGroup("/Windows"), "Cloned window geometry");
        for (auto key : {"/Network/Telnet", "/Network/Commands", "/Network/Spectrum", "/Network/TCISpots"})
            check(!conf.ReadBool(key, true), "Clone enabled network services");
        check(conf.Read("/Network/Password", "").empty(), "Cloned password");
        rejects<ProfileBusy>([&] { store.remove(copy); });
        rejects<ProfileBusy>([&] { store.rename(copy, "changed", &active); });
        rejects<ProfileBusy>([&] { store.replace(copy, {}, nullptr); });
        other.rename(owner.profile, "QTH $HOME", &owner);
        conf.Write("/TCI/Receiver", 0L);
        check(other.save(owner), "Failed independent save");
        check(c.ReadLong("/TCI/Receiver", 0) == 1, "Changed another instance");
    }
    {
        auto reopened = store.open(copy.id);
        check(reopened.profile.name == "QTH $HOME" && reopened.config->ReadLong("/TCI/Receiver", 1) == 0,
              "Rename or save changed the configuration");
        auto replaced = store.replace(reopened.profile, "default", &reopened);
        check(replaced.config->ReadLong("/TCI/Receiver", 0) == 1 && !replaced.profile.name.empty(),
              "Clone from failed");
        rejects<ProfileBusy>([&] { other.open(copy.id); });
    }
    store.replace(copy, {}, nullptr);
    check(!store.open(copy.id).config->HasGroup("/TCI"), "Reset left old settings behind");
    // An unreadable selection should not lock out unrelated configurations.
    const auto bad = root / "profiles" / copy.id.ToStdString() / "settings.ini";
    fs::remove(bad);
    fs::create_directory(bad);
    rejects([&] { store.open(copy.id); });
    check(store.open(second.id).profile.name == "RX2", "One unreadable configuration blocked another");
    fs::remove(bad);
    const auto keep = root / "profiles" / copy.id.ToStdString() / "user.txt";
    std::ofstream(keep) << "do not delete";
    other.remove(copy);
    rejects([&] { store.open(copy.id); });
    check(fs::exists(keep) && fs::exists(data / "Master.dta"), "Deleted unrelated files");
    check(store.list().size() == 2, "Bad configuration count");
    check(store.open(second.id).config->ReadLong("/Network/Port", 0) == second.port, "Other settings changed");

    auto scp = data / "SuperCheckPartial.scp";
    publishFile(scp, "old", 3);
    rejects([&] {
        publishFile(scp, "bad", 3, [](const auto&) { throw std::runtime_error("invalid"); });
    });
    std::string contents;
    std::ifstream(scp) >> contents;
    check(contents == "old", "Invalid update replaced the callsign database");
    FileLock update(data / "SuperCheckPartial.lock");
    check(update.held() && !FileLock(data / "SuperCheckPartial.lock").held(), "Concurrent download not blocked");
}
}

int main() {
    const auto dir = fs::temp_directory_path() / ("morse-profiles-" + std::to_string(wxGetProcessId()));
    try {
        exerciseDecoderLimit();
        check(fs::create_directory(dir), "Cannot create temporary profile directory");
        try { exercise(dir); }
        catch (...) { fs::remove_all(dir); throw; }
        fs::remove_all(dir);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
