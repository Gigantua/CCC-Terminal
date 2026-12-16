#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "../shell/os.h"
#include "../shell/util.h"

// One number for the environment a ccc window runs in, to tell whether the hidden ccc (background.h) runs its programs in
// the same one.
namespace environmentid {

inline uint32_t hash(const std::string& s, uint32_t h = 2166136261u) {
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}

// Not the variables that differ without a meaning for programs: the folders of drives, Explorer's own, ccc's own, cmd.exe's
// prompt; and APPDATA, as the hidden ccc is found by it. On Linux and macOS also not what each terminal, launcher and
// service manager says about itself.
inline bool counts(const std::string& entry) {
    for (const char* prefix : { "=", "EFC_", "FPS_BROWSER_", "CCC_", "PROMPT=", "APPDATA=",
#ifndef _WIN32
                                "_=", "PWD=", "OLDPWD=", "SHLVL=", "TERM=", "TERM_", "COLORTERM=", "LINES=", "COLUMNS=", "WINDOWID=", "VTE_", "GNOME_TERMINAL_",
                                "KONSOLE_", "ITERM_", "DESKTOP_STARTUP_ID=", "DESKTOP_AUTOSTART_ID=", "XDG_ACTIVATION_TOKEN=", "GIO_LAUNCHED_", "INVOCATION_ID=",
                                "JOURNAL_STREAM=", "MOTD_SHOWN=", "SYSTEMD_EXEC_PID=", "MANAGERPID", "MEMORY_PRESSURE_", "XPC_", "__CF", "SECURITYSESSIONID=", "LAUNCHINSTANCEID=",
#endif
                              })
        if (ccc::ieq(entry.substr(0, strlen(prefix)), prefix)) return false;
    return true;
}

inline std::string upper(std::string s) {
    for (char& c : s) c = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    return s;
}

// PATH without the folders it names again: Windows drops some of them for one process and keeps them for another.
inline std::string folders(const std::string& path) {
#ifdef _WIN32
    constexpr char SEPARATOR = ';';
#else
    constexpr char SEPARATOR = ':';
#endif
    std::vector<std::string> seen;
    std::string out;
    for (size_t at = 0; at < path.size();) {
        size_t end = (std::min)(path.find(SEPARATOR, at), path.size());
        std::string f = path.substr(at, end - at);
#ifdef _WIN32
        f = upper(f);
#endif
        at = end + 1;
        if (f.empty() || std::find(seen.begin(), seen.end(), f) != seen.end()) continue;
        seen.push_back(f);
        out += f + SEPARATOR;
    }
    return out;
}

inline uint32_t current() {
    std::vector<std::string> all;
    for (const std::string& e : os::environment()) {
        size_t eq = e.find('=', 1);
        if (eq == std::string::npos || !counts(e)) continue;
        std::string name = upper(e.substr(0, eq)), value = e.substr(eq + 1);
        all.push_back(name + "=" + (name == "PATH" ? folders(value) : value));
    }
    std::sort(all.begin(), all.end());
    uint32_t h = hash("");
    for (const std::string& e : all) h = hash(e, hash("\n", h));
    return h;
}

// A tab's shell changes its environment as it starts (cmd's AutoRun, conda's for example), and a window opened from that tab
// inherits the changes. CCC_ENV names both environments, so that such a window counts as running in the first one, unless
// more has changed since.
inline uint32_t origin() {
    uint32_t now = current();
    const char* noted = std::getenv("CCC_ENV");
    char* rest = nullptr;
    uint32_t before = noted ? (uint32_t)strtoul(noted, &rest, 16) : 0;
    return noted && *rest == '-' && (uint32_t)strtoul(rest + 1, nullptr, 16) == now ? before : now;
}

inline std::string note(uint32_t before) {
    char text[32];
    snprintf(text, sizeof text, "%08x-%08x", before, current());
    return text;
}

}
