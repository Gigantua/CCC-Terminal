#pragma once
#include <cstdio>
#include <cstdlib>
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

// Tabs stay open, as in Notepad++: while a window runs it keeps its tabs' folders in sessions/<pid>.txt, held open and locked.
// Closing the window keeps the file; only a window whose last tab ended deletes it. A file nobody holds belongs to a window
// that was closed, crashed or ended with Windows, and the next ccc reopens its tabs. A tab that runs Claude Code also keeps
// the Claude session's id (see claudeHook) and reopens with `claude --resume <id>`.
struct SessionTab {
    std::string folder, claude;
};

class Session {
public:
    struct Restored {
        std::vector<SessionTab> tabs;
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

    void save(const std::vector<SessionTab>& tabs, int active) {
        std::string text = "active=" + std::to_string(active) + "\n";
        for (const SessionTab& t : tabs) {
            text += "tab=" + t.folder + "\n";
            if (!t.claude.empty()) text += "claude=" + t.claude + "\n";
        }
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

    // The last tab ended: nothing to restore.
    void end() {
        if (!release()) return;
        std::error_code ec;
        std::filesystem::remove(file, ec);
    }

    // The window was closed with its tabs: the file stays for the next ccc.
    void keep() { release(); }

    // Takes the tabs of every window that is gone, or with a pid only that window's (a restart after a reboot).
    // Renaming claims a file, so two new windows never both restore it.
    static Restored claimOrphans(unsigned long onlyPid = 0) {
        Restored r;
        std::filesystem::path d = dir();
        std::error_code ec;
        if (d.empty() || !std::filesystem::is_directory(d, ec)) return r;
        std::vector<std::filesystem::path> found;
        for (const auto& e : std::filesystem::directory_iterator(d, ec))
            if (e.path().extension() == ".txt" && (!onlyPid || e.path().stem() == std::to_string(onlyPid))) found.push_back(e.path());
        int claimed = 0;
        for (const std::filesystem::path& p : found) {
            std::filesystem::path mine = d / ("claimed-" + std::to_string(processId()) + "-" + std::to_string(claimed) + ".tmp");
            std::string text;
            if (!claim(p, mine, text)) continue;
            ++claimed;
            std::filesystem::remove(mine, ec);
            int active = 0, base = (int)r.tabs.size();
            size_t at = 0;
            while (at < text.size()) {
                size_t end = text.find('\n', at);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(at, end - at);
                at = end + 1;
                if (line.rfind("active=", 0) == 0) active = atoi(line.c_str() + 7);
                else if (line.rfind("tab=", 0) == 0) r.tabs.push_back({ line.substr(4), std::string() });
                else if (line.rfind("claude=", 0) == 0 && (int)r.tabs.size() > base) r.tabs.back().claude = line.substr(7);
            }
            if (base == 0) r.active = active;
        }
        if (r.active < 0 || r.active >= (int)r.tabs.size()) r.active = 0;
        return r;
    }

    // Where a tab's Claude session id is kept: claude/<tab id>.txt, written by claudeHook.
    static std::filesystem::path claudeFile(const std::string& tabId) {
        std::filesystem::path d = dir();
        return d.empty() || tabId.empty() ? std::filesystem::path() : d.parent_path() / "claude" / (tabId + ".txt");
    }

    // `ccc --claude-hook`, a Claude Code SessionStart and SessionEnd hook. Claude Code passes the session as JSON on stdin,
    // and CCC_TAB names the ccc tab it runs in. SessionStart (startup, resume, clear, compact) records the session's id for
    // the tab; SessionEnd forgets it. Outside ccc there is no CCC_TAB, and the hook does nothing.
    static int claudeHook() {
        const char* tab = std::getenv("CCC_TAB");
        if (!tab || !*tab) return 0;
        std::string in;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) in.append(buf, n);
        std::string id = jsonString(in, "session_id"), event = jsonString(in, "hook_event_name");
        // What follows `claude --resume` when the tab reopens: a session started without permission prompts (as with a
        // `claude --dangerously-skip-permissions` alias) reopens the same way.
        std::string resume = id;
        if (jsonString(in, "permission_mode") == "bypassPermissions") resume += " --dangerously-skip-permissions";
        std::filesystem::path f = claudeFile(tab);
        if (id.empty() || f.empty()) return 0;
        std::error_code ec;
        if (event == "SessionEnd") {
            if (readText(f).rfind(id, 0) == 0) std::filesystem::remove(f, ec);
        }
        else if (event == "SessionStart") {
            std::filesystem::create_directories(f.parent_path(), ec);
            std::filesystem::path tmp = f;
            tmp += ".tmp";
            if (FILE* out = openFile(tmp, true)) {
                fwrite(resume.data(), 1, resume.size(), out);
                fclose(out);
                std::filesystem::rename(tmp, f, ec);
            }
        }
        return 0;
    }

    static std::string readText(const std::filesystem::path& f) {
        std::string text;
        if (FILE* in = openFile(f, false)) {
            char buf[256];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) text.append(buf, n);
            fclose(in);
        }
        return text;
    }

private:
    // Windows: the wide name, as the profile folder may not fit the ANSI code page.
    static FILE* openFile(const std::filesystem::path& f, bool write) {
#ifdef _WIN32
        return _wfopen(f.c_str(), write ? L"wb" : L"rb");
#else
        return fopen(f.c_str(), write ? "wb" : "rb");
#endif
    }

    bool release() {
#ifdef _WIN32
        if (handle == INVALID_HANDLE_VALUE) return false;
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
#else
        if (fd < 0) return false;
        ::close(fd);
        fd = -1;
#endif
        return true;
    }

    // The string value of a top-level key in Claude Code's hook JSON. Session ids and event names need no escapes.
    static std::string jsonString(const std::string& json, const std::string& key) {
        size_t at = json.find("\"" + key + "\"");
        if (at == std::string::npos) return std::string();
        at = json.find(':', at + key.size() + 2);
        if (at == std::string::npos) return std::string();
        at = json.find('"', at);
        if (at == std::string::npos) return std::string();
        size_t end = json.find('"', at + 1);
        return end == std::string::npos ? std::string() : json.substr(at + 1, end - at - 1);
    }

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

public:
    static unsigned long processId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return (unsigned long)getpid();
#endif
    }

private:
    static bool claim(const std::filesystem::path& from, const std::filesystem::path& to, std::string& text) {
#ifdef _WIN32
        // Fails with a sharing violation while the owning window still holds the file.
        if (!MoveFileW(from.c_str(), to.c_str())) return false;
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
