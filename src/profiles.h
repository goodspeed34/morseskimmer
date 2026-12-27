// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/fileconf.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <vector>

// Never unlink a lock file while another process may have it open. The kernel
// owns the lock, so an interrupted process doesn't leave a stale reservation.
class FileLock {
public:
    explicit FileLock(const std::filesystem::path& path, bool wait = false);
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    bool held() const;
private:
#ifdef _WIN32
    void* handle_;
#else
    int fd_;
#endif
};

void publishFile(const std::filesystem::path& path, const void* data, size_t size,
                 const std::function<void(const std::filesystem::path&)>& validate = {});

struct Profile {
    wxString id, name;
    bool busy = false, readable = true;
    long mode = 0;
    bool telnet = false;
    long port = 7300, listener = 50051;

    wxString label() const;
    bool matches(const wxString& value) const;
};

struct ProfileBusy : std::runtime_error {
    ProfileBusy() : std::runtime_error("This configuration is already in use.") {}
};

struct ProfileSession {
    Profile profile;
    std::shared_ptr<FileLock> lock;
    std::unique_ptr<wxFileConfig> config;
};

class ProfileStore {
public:
    ProfileStore();
    ProfileStore(std::filesystem::path root, std::filesystem::path data);
    wxString dataDirectory() const;
    std::string defaultLanguage() const;
    std::vector<Profile> list() const;
    ProfileSession open(const wxString& id) const;
    bool save(const ProfileSession& active) const;

    Profile create(wxString name, const wxString& source = {}) const;
    void rename(Profile& target, wxString name, const ProfileSession* owner) const;
    void remove(const Profile& target) const;
    // An empty source resets to factory settings. Keep the reservation when
    // replacing the current configuration and rebuilding its window.
    ProfileSession replace(const Profile& target, const wxString& source, const ProfileSession* owner) const;

private:
    std::filesystem::path root_, data_;
    std::filesystem::path directory(const wxString& id) const;
    std::filesystem::path lockPath(const wxString& id) const;
    std::vector<Profile> entries() const;
    std::unique_ptr<wxFileConfig> makeSettings(const std::vector<Profile>& all,
                                              const wxString& source, const wxString& target) const;
};
