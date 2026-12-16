#pragma once
#ifndef _WIN32
#include "autostart_posix.h"
#else
#include <filesystem>
#include <string>
#include "../shell/os.h"
#include "../shell/util.h"
#include "usersettings.h"

// "Auto start on login": an entry in the user's Run key starts `ccc --background`, the hidden ccc of background.h. The entry
// itself is the setting.
namespace autostart {

// Windows 95, 98 and Me have little that is worth keeping ready.
inline bool supported() { return !winx::win9x(); }

constexpr UINT WM_SETTINGS_CHANGED = WM_APP + 4;
constexpr wchar_t HIDDEN_CLASS[] = L"cccBackground";
constexpr wchar_t RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Where Task Manager turns entries off: an odd first byte.
constexpr wchar_t APPROVED_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

// The program the entry starts, or empty when nothing starts at login.
inline std::string program() {
    auto read = [](const wchar_t* path, void* data, DWORD size) {
        HKEY key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
        bool ok = RegQueryValueExW(key, L"ccc", nullptr, nullptr, static_cast<BYTE*>(data), &size) == ERROR_SUCCESS;
        RegCloseKey(key);
        return ok;
    };
    wchar_t line[1024] = {};
    BYTE approved[12] = {};
    if (!read(RUN_KEY, line, sizeof line - sizeof(wchar_t)) || (read(APPROVED_KEY, approved, sizeof approved) && approved[0] & 1)) return std::string();
    std::string s = ccc::U(line);
    size_t end = s.empty() || s[0] != '"' ? std::string::npos : s.find('"', 1);
    return end == std::string::npos ? std::string() : s.substr(1, end - 1);
}

inline bool set(bool on) {
    auto remove = [](const wchar_t* path) {
        HKEY key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
        RegDeleteValueW(key, L"ccc");
        RegCloseKey(key);
    };
    remove(APPROVED_KEY);
    if (!on) { remove(RUN_KEY); return true; }
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    std::wstring line = ccc::W("\"" + os::selfPath() + "\" --background");
    bool ok = RegSetValueExW(key, L"ccc", 0, REG_SZ, reinterpret_cast<const BYTE*>(line.c_str()), (DWORD)((line.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

// The hidden ccc is found by the settings folder it serves.
inline std::wstring name() { return UserSettings::path().parent_path().wstring(); }

inline HWND hidden() { return FindWindowW(HIDDEN_CLASS, name().c_str()); }

inline bool running() { return hidden() != nullptr; }

inline bool start(const std::string& exe) {
    os::Spawn s;
    s.exe = exe;
    s.cmdline = "\"" + exe + "\" --background";
    // Not the folder of the tab that starts it, which could not be removed then.
    s.dir = ccc::U(name());
    s.noConsole = true;
    os::Process p;
    int error = 0;
    if (!os::spawn(s, p, error)) return false;
    os::closeProcess(p);
    return true;
}

inline void stop() {
    if (HWND h = hidden()) PostMessageW(h, WM_CLOSE, 0, 0);
}

// Tells every ccc, the hidden one too, to read the settings and to look for the hidden ccc again.
inline void announce() {
    EnumWindows([](HWND w, LPARAM) -> BOOL {
        wchar_t cls[16] = {};
        if (GetClassNameW(w, cls, 16) && (!wcscmp(cls, L"ccc") || !wcscmp(cls, HIDDEN_CLASS))) PostMessageW(w, WM_SETTINGS_CHANGED, 0, 0);
        return TRUE;
    }, 0);
}

// A window hears it as a message (WM_SETTINGS_CHANGED).
inline bool announced() { return false; }

}
#endif
