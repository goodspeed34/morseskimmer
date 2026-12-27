// SPDX-License-Identifier: GPL-3.0-or-later
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include "profiles.h"

#include <wx/file.h>
#include <wx/filename.h>
#include <wx/intl.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>
#include <algorithm>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {
wxString asString(const fs::path& path) { return wxString::FromUTF8(path.u8string()); }
fs::path asPath(const wxString& text) { return fs::u8path(text.ToStdString(wxConvUTF8)); }

void ensureDirectory(const fs::path& dir) {
    std::error_code ec;
    const bool created = fs::create_directories(dir, ec);
    if (!created && !fs::is_directory(dir))
        throw fs::filesystem_error("Could not create configuration directory", dir, ec);
#ifndef _WIN32
    if (created && chmod(dir.c_str(), 0700) != 0)
        throw std::system_error(errno, std::generic_category(), "chmod");
#endif
}

fs::path legacyDirectory() {
    return asPath(wxStandardPaths::Get().GetUserLocalDataDir());
}

fs::path appDirectory(bool data) {
#ifdef __linux__
    wxString base;
    if (!wxGetEnv(data ? "XDG_DATA_HOME" : "XDG_CONFIG_HOME", &base) || !asPath(base).is_absolute())
        base = wxFileName::GetHomeDir() + (data ? "/.local/share" : "/.config");
    return asPath(base) / "morseskimmer";
#else
    (void)data;
    return legacyDirectory();
#endif
}

#ifdef __linux__
void importLegacyFile(const fs::path& from, const fs::path& to) {
    if (fs::exists(to) || !fs::is_regular_file(from)) return;

    const auto temporaryName = wxFileName::CreateTempFileName(asString(to) + ".import-");
    if (temporaryName.empty()) throw std::runtime_error("Could not stage a file for the XDG directory.");
    const auto temporary = asPath(temporaryName);
    try {
        fs::copy_file(from, temporary, fs::copy_options::overwrite_existing);
        fs::last_write_time(temporary, fs::last_write_time(from));
        // Publish the complete file without replacing a file another instance just created.
        if (renameat2(AT_FDCWD, temporary.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
            return;
        const auto error = errno;
        if (error == ENOSYS || error == EINVAL || error == EOPNOTSUPP)
            fs::copy_file(temporary, to, fs::copy_options::skip_existing);
        else if (error != EEXIST)
            throw fs::filesystem_error("Could not import the legacy file", from, to,
                                       std::error_code(error, std::generic_category()));
    } catch (...) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
    fs::remove(temporary);
}
#endif

std::unique_ptr<wxFileConfig> readConfig(const fs::path& path = {}) {
    // All writes go through publishFile, including the final save on close.
    wxMemoryBuffer bytes;
    if (!path.empty() && fs::exists(path)) {
        // Callers provide the appropriate UI, including for a failed background
        // refresh. Don't let wxFile enqueue a separate modal error dialog.
        wxLogNull quiet;
        if (!fs::is_regular_file(path)) throw std::runtime_error("Could not read the configuration file.");
        wxFile file(asString(path));
        const auto size = file.IsOpened() ? file.Length() : wxInvalidOffset;
        if (size < 0 || size > 16 * 1024 * 1024)
            throw std::runtime_error("Could not read the configuration file.");
        const auto length = static_cast<size_t>(size);
        if (length) {
            if (file.Read(bytes.GetWriteBuf(length), length) != size)
                throw std::runtime_error("Could not read the configuration file.");
            bytes.UngetWriteBuf(length);
        }
    }
    wxMemoryInputStream input(bytes.GetDataLen() ? bytes.GetData() : "", bytes.GetDataLen());
    auto config = std::make_unique<wxFileConfig>(input);
    config->DisableAutoSave();
    config->SetExpandEnvVars(false);
    return config;
}

wxString profileName(const fs::path& dir, const wxString& id) {
    const auto name = readConfig(dir / "profile.ini")->Read("/Name", "");
    return name.empty() && id == "default" ? wxString("Default") : name;
}

void describe(Profile& p, const wxFileConfig& config) {
    p.readable = true;
    p.mode = config.ReadLong("/Receiver/Mode", 0);
    p.telnet = config.ReadBool("/Network/Telnet", false);
    p.port = config.ReadLong("/Network/Port", 7300);
    p.listener = config.ReadLong("/SdrConsole/Listener", 50051);
}

void writeConfig(const fs::path& path, wxFileConfig& config) {
    wxMemoryOutputStream out;
    if (!config.Save(out, wxConvUTF8) || !out.IsOk())
        throw std::runtime_error("Could not save settings.");
    publishFile(path, out.GetOutputStreamBuffer()->GetBufferStart(), out.GetSize());
}

const Profile& findEntry(const std::vector<Profile>& profiles, const wxString& id) {
    const auto it = std::find_if(profiles.begin(), profiles.end(), [&](const Profile& p) { return p.id == id; });
    if (it == profiles.end()) throw std::runtime_error("This configuration no longer exists.");
    return *it;
}

void checkName(wxString& name, const std::vector<Profile>& all, const wxString& except = {}) {
    name.Trim().Trim(false);
    if (name.empty() || name.length() > 64 ||
        std::any_of(name.begin(), name.end(), [](wxUniChar c) { return c < 32 || c == 127; }))
        throw std::runtime_error("Enter a configuration name of 1 to 64 printable characters.");
    for (const auto& p : all)
        if (p.id != except && p.matches(name))
            throw std::runtime_error("A configuration with this name already exists.");
}

// Probe without listening. The service must still check its bind at startup.
template<class Protocol>
bool portFree(boost::asio::io_context& io, unsigned short port) {
    boost::system::error_code error;
    typename Protocol::socket socket(io);
    socket.open(Protocol::v4(), error);
    if (!error) socket.bind(typename Protocol::endpoint(Protocol::v4(), port), error);
    return error != boost::asio::error::address_in_use;
}

void writeName(const fs::path& dir, const wxString& name) {
    auto config = readConfig();
    config->Write("/Name", name);
    writeConfig(dir / "profile.ini", *config);
}
}

FileLock::FileLock(const fs::path& path, bool wait) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (held()) return;
        const auto error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION)
            throw std::system_error(error, std::system_category(), "CreateFile");
#else
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "open");
        if (flock(fd_, LOCK_EX | LOCK_NB) == 0) return;
        const auto error = errno;
        ::close(fd_);
        fd_ = -1;
        if (error != EWOULDBLOCK && error != EAGAIN)
            throw std::system_error(error, std::generic_category(), "flock");
#endif
        if (!wait) return;
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("Configurations are busy. Please try again.");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

bool FileLock::held() const {
#ifdef _WIN32
    return handle_ != INVALID_HANDLE_VALUE;
#else
    return fd_ >= 0;
#endif
}

FileLock::~FileLock() {
    if (!held()) return;
#ifdef _WIN32
    CloseHandle(handle_);
#else
    ::close(fd_);
#endif
}

void publishFile(const fs::path& path, const void* data, size_t size,
                 const std::function<void(const fs::path&)>& validate) {
    wxFile file;
    const auto name = wxFileName::CreateTempFileName(asString(path) + ".tmp-", &file);
    if (name.empty()) throw std::runtime_error("Could not create a temporary file.");
    const auto staged = asPath(name);
    try {
        if ((size && file.Write(data, size) != size) || !file.Close())
            throw std::runtime_error("Could not write the temporary file.");
        if (validate) validate(staged);
        fs::rename(staged, path);
    } catch (...) {
        file.Close();
        std::error_code ignored;
        fs::remove(staged, ignored);
        throw;
    }
}

wxString Profile::label() const {
    return id == "default" && name == "Default" ? _("Default") : name;
}

bool Profile::matches(const wxString& value) const {
    return name.CmpNoCase(value) == 0 || (id == "default" &&
           (value.CmpNoCase("Default") == 0 || value == wxString::FromUTF8("默认配置")));
}

ProfileStore::ProfileStore() : ProfileStore(appDirectory(false), appDirectory(true)) {
#ifdef __linux__
    FileLock guard(lockPath("catalog"), true);
    const auto old = legacyDirectory();
    importLegacyFile(old / "settings.ini", root_ / "settings.ini");
    for (auto name : {"SuperCheckPartial.scp", "Master.dta"})
        importLegacyFile(old / name, data_ / name);
#endif
}

ProfileStore::ProfileStore(fs::path root, fs::path data) : root_(std::move(root)), data_(std::move(data)) {
    for (const auto& dir : {root_, data_, root_ / "profiles", root_ / "locks"}) ensureDirectory(dir);
}

wxString ProfileStore::dataDirectory() const { return asString(data_); }

std::string ProfileStore::defaultLanguage() const {
    FileLock guard(lockPath("catalog"), true);
    try { return readConfig(root_ / "settings.ini")->Read("/Misc/Language", "system").ToStdString(wxConvUTF8); }
    catch (const std::runtime_error&) { return "system"; }
}

fs::path ProfileStore::directory(const wxString& id) const {
    if (id == "default") return root_;
    if (id.empty() || id.find_first_not_of("0123456789") != wxString::npos)
        throw std::runtime_error("Invalid configuration identifier.");
    const auto path = root_ / "profiles" / asPath(id);
    if (fs::is_symlink(path)) throw std::runtime_error("Invalid configuration directory.");
    return path;
}

fs::path ProfileStore::lockPath(const wxString& id) const {
    return root_ / "locks" / asPath(id + ".lock");
}

std::vector<Profile> ProfileStore::entries() const {
    std::vector<Profile> all;
    const auto add = [&](const wxString& id) {
        const auto dir = directory(id);
        Profile p{id, id == "default" ? "Default" : ""};
        try {
            p.name = profileName(dir, id);
            if (p.name.empty()) return;
            describe(p, *readConfig(dir / "settings.ini"));
        } catch (const std::runtime_error&) {
            // An inaccessible file in another profile must not prevent startup.
            if (p.name.empty()) p.name = id;
            p.readable = false;
        }
        all.push_back(std::move(p));
    };
    add("default");
    for (const auto& file : fs::directory_iterator(root_ / "profiles")) {
        const auto id = asString(file.path().filename());
        if (!file.is_symlink() && file.is_directory() && id.find_first_not_of("0123456789") == wxString::npos)
            add(id);
    }
    std::sort(all.begin() + 1, all.end(), [](const Profile& a, const Profile& b) {
        return a.name.CmpNoCase(b.name) < 0;
    });
    return all;
}

std::vector<Profile> ProfileStore::list() const {
    FileLock guard(lockPath("catalog"), true);
    auto all = entries();
    for (auto& p : all) p.busy = !FileLock(lockPath(p.id)).held();
    return all;
}

ProfileSession ProfileStore::open(const wxString& id) const {
    FileLock guard(lockPath("catalog"), true);
    const auto dir = directory(id);
    const auto name = profileName(dir, id);
    if (name.empty()) throw std::runtime_error("This configuration no longer exists.");
    auto lock = std::make_shared<FileLock>(lockPath(id));
    if (!lock->held()) throw ProfileBusy();
    auto config = readConfig(dir / "settings.ini");
    Profile entry{id, name};
    describe(entry, *config);
    return {std::move(entry), std::move(lock), std::move(config)};
}

bool ProfileStore::save(const ProfileSession& active) const {
    try {
        FileLock guard(lockPath("catalog"), true);
        writeConfig(directory(active.profile.id) / "settings.ini", *active.config);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::unique_ptr<wxFileConfig> ProfileStore::makeSettings(const std::vector<Profile>& all,
                                                       const wxString& source, const wxString& target) const {
    auto c = source.empty() ? readConfig() : readConfig(directory(findEntry(all, source).id) / "settings.ini");
    if (!source.empty()) {
        for (auto key : {"/Network/Telnet", "/Network/Commands", "/Network/Spectrum", "/Network/TCISpots"})
            c->Write(key, false);
        c->Write("/Network/Password", "");
        c->DeleteGroup("/Windows");
    }
    boost::asio::io_context io;
    const auto nextPort = [&](long start, long Profile::*member, auto available) {
        for (long port = start; port <= 65535; ++port)
            if (std::none_of(all.begin(), all.end(), [&](const Profile& p) {
                return p.id != target && p.*member == port;
            }) && available(io, static_cast<unsigned short>(port))) return port;
        throw std::runtime_error("No unused listener port is available.");
    };
    c->Write("/Network/Port", nextPort(7300, &Profile::port, portFree<boost::asio::ip::tcp>));
    c->Write("/SdrConsole/Listener", nextPort(50051, &Profile::listener, portFree<boost::asio::ip::udp>));
    return c;
}

Profile ProfileStore::create(wxString name, const wxString& source) const {
    FileLock guard(lockPath("catalog"), true);
    const auto all = entries();
    checkName(name, all);
    auto c = makeSettings(all, source, {});
    auto number = std::chrono::system_clock::now().time_since_epoch().count();
    wxString id;
    do {
        id = wxString::Format("%lld", static_cast<long long>(number++));
    } while (fs::exists(directory(id)));
    const auto dir = directory(id);
    ensureDirectory(dir);
    // Metadata is the commit marker. A partially written profile isn't listed.
    try {
        writeConfig(dir / "settings.ini", *c);
        writeName(dir, name);
    } catch (...) {
        std::error_code ignored;
        fs::remove(dir / "settings.ini", ignored);
        fs::remove(dir, ignored);
        throw;
    }
    Profile entry{id, name};
    describe(entry, *c);
    return entry;
}

void ProfileStore::rename(Profile& target, wxString name, const ProfileSession* owner) const {
    FileLock guard(lockPath("catalog"), true);
    const auto all = entries();
    findEntry(all, target.id);
    checkName(name, all, target.id);
    const auto lock = owner && owner->profile.id == target.id ? owner->lock :
                      std::make_shared<FileLock>(lockPath(target.id));
    if (!lock->held()) throw ProfileBusy();
    writeName(directory(target.id), name);
    target.name = name;
}

void ProfileStore::remove(const Profile& target) const {
    FileLock guard(lockPath("catalog"), true);
    findEntry(entries(), target.id);
    if (target.id == "default") throw std::runtime_error("The default configuration cannot be deleted.");
    FileLock lock(lockPath(target.id));
    if (!lock.held()) throw ProfileBusy();
    const auto dir = directory(target.id);
    fs::remove(dir / "profile.ini");
    fs::remove(dir / "settings.ini");
    // Never recursively delete user files in a configuration directory.
    if (fs::is_empty(dir)) fs::remove(dir);
}

ProfileSession ProfileStore::replace(const Profile& target, const wxString& source,
                                     const ProfileSession* owner) const {
    FileLock guard(lockPath("catalog"), true);
    const auto all = entries();
    auto entry = findEntry(all, target.id);
    auto lock = owner && owner->profile.id == entry.id ? owner->lock :
                std::make_shared<FileLock>(lockPath(entry.id));
    if (!lock->held()) throw ProfileBusy();
    auto c = makeSettings(all, source, entry.id);
    writeConfig(directory(entry.id) / "settings.ini", *c);
    describe(entry, *c);
    return {std::move(entry), std::move(lock), std::move(c)};
}
