#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include "settings.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

// Crash recovery, as in Notepad++: while a window runs it keeps its tabs' folders in sessions/<pid>.txt, held open and locked.
// A clean exit deletes the file. A file nobody holds belongs to a window that crashed or was killed, and the next ccc reopens its tabs.
class Session {
public:
    struct Restored {
        std::vector<std::string> folders;
        int active = 0;
    };

    ~Session() { end(); }

    bool begin() {
        std::filesystem::path d = dir();
        if (d.empty()) return false;
        std::error_code ec;
        std::filesystem::create_directories(d, ec);
        file = d / (std::to_string(processId()) + ".txt");
#ifdef _WIN32
        // No FILE_SHARE_DELETE: nobody can rename or delete the file while this window lives.
        handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        return handle != INVALID_HANDLE_VALUE;
#else
        fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); fd = -1; }
        return fd >= 0;
#endif
    }

    void save(const std::vector<std::string>& folders, int active) {
        std::string text = "active=" + std::to_string(active) + "\n";
        for (const std::string& f : folders) text += "tab=" + f + "\n";
        if (text == written) return;
        written = text;
#ifdef _WIN32
        if (handle == INVALID_HANDLE_VALUE) return;
        DWORD done = 0;
        SetFilePointer(handle, 0, nullptr, FILE_BEGIN);
        WriteFile(handle, text.data(), (DWORD)text.size(), &done, nullptr);
        SetEndOfFile(handle);
#else
        if (fd < 0) return;
        if (pwrite(fd, text.data(), text.size(), 0) == (ssize_t)text.size()) (void)ftruncate(fd, (off_t)text.size());
#endif
    }

    // A clean exit: nothing to restore.
    void end() {
#ifdef _WIN32
        if (handle == INVALID_HANDLE_VALUE) return;
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
#else
        if (fd < 0) return;
        ::close(fd);
        fd = -1;
#endif
        std::error_code ec;
        std::filesystem::remove(file, ec);
    }

    // Takes the tabs of every window that died without a clean exit. Renaming claims a file, so two new windows never both restore it.
    static Restored claimOrphans() {
        Restored r;
        std::filesystem::path d = dir();
        std::error_code ec;
        if (d.empty() || !std::filesystem::is_directory(d, ec)) return r;
        std::vector<std::filesystem::path> found;
        for (const auto& e : std::filesystem::directory_iterator(d, ec))
            if (e.path().extension() == ".txt") found.push_back(e.path());
        int claimed = 0;
        for (const std::filesystem::path& p : found) {
            std::filesystem::path mine = d / ("claimed-" + std::to_string(processId()) + "-" + std::to_string(claimed) + ".tmp");
            std::string text;
            if (!claim(p, mine, text)) continue;
            ++claimed;
            std::filesystem::remove(mine, ec);
            int active = 0, base = (int)r.folders.size();
            size_t at = 0;
            while (at < text.size()) {
                size_t end = text.find('\n', at);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(at, end - at);
                at = end + 1;
                if (line.rfind("active=", 0) == 0) active = atoi(line.c_str() + 7);
                else if (line.rfind("tab=", 0) == 0) r.folders.push_back(line.substr(4));
            }
            if (base == 0) r.active = active;
        }
        if (r.active < 0 || r.active >= (int)r.folders.size()) r.active = 0;
        return r;
    }

private:
    std::filesystem::path file;
    std::string written;
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif

    static std::filesystem::path dir() {
        std::filesystem::path settings = WindowSettings::path();
        return settings.empty() ? settings : settings.parent_path() / "sessions";
    }

    static unsigned long processId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return (unsigned long)getpid();
#endif
    }

    static bool claim(const std::filesystem::path& from, const std::filesystem::path& to, std::string& text) {
#ifdef _WIN32
        // Fails with a sharing violation while the owning window still holds the file.
        if (!MoveFileExW(from.c_str(), to.c_str(), 0)) return false;
        HANDLE h = CreateFileW(to.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return true;
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(h, buf, sizeof buf, &n, nullptr) && n) text.append(buf, n);
        CloseHandle(h);
        return true;
#else
        int f = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
        if (f < 0) return false;
        // The owner holds the lock until it exits, cleanly or not.
        if (flock(f, LOCK_EX | LOCK_NB) != 0 || ::rename(from.c_str(), to.c_str()) != 0) { ::close(f); return false; }
        char buf[4096];
        ssize_t n;
        while ((n = ::read(f, buf, sizeof buf)) > 0) text.append(buf, (size_t)n);
        ::close(f);
        return true;
#endif
    }
};
