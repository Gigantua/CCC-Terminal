#pragma once
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include "../shell/os.h"
#include "usersettings.h"

// "Auto start on login" on Linux and macOS: a file in the folder the desktop reads at login starts `ccc --background`, the
// hidden ccc of background.h. The file itself is the setting.
namespace autostart {

inline bool supported() { return true; }

// What a window or the SETTINGS command asks of the hidden ccc, through a socket in the settings folder.
enum class Ask : uint32_t { STATE, TAKE, RELOAD, STOP };

constexpr uint32_t MAX_COMMAND = 1 << 16;

struct Request { uint32_t build, environment; Ask what; uint32_t size; };

inline std::filesystem::path file(const char* name) {
    std::filesystem::path p = UserSettings::path();
    return p.empty() ? p : p.parent_path() / name;
}

inline bool address(sockaddr_un& a) {
    std::string path = file("background.sock").string();
    a = {};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}

// Neither side may hang the other.
inline void limit(int s) {
    fcntl(s, F_SETFD, FD_CLOEXEC);
    timeval t = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
}

// A connection to the hidden ccc with the request sent, or -1: there is none.
inline int request(Ask what, const std::string& command = std::string(), uint32_t build = 0, uint32_t environment = 0) {
    sockaddr_un to;
    int s = address(to) && command.size() <= MAX_COMMAND ? socket(AF_UNIX, SOCK_STREAM, 0) : -1;
    if (s < 0) return -1;
    limit(s);
    Request r = { build, environment, what, (uint32_t)command.size() };
    std::string bytes(reinterpret_cast<const char*>(&r), sizeof r);
    bytes += command;
#ifdef MSG_NOSIGNAL
    int flags = MSG_NOSIGNAL;
#else
    int flags = 0;
#endif
    if (connect(s, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0 && ::send(s, bytes.data(), bytes.size(), flags) == (ssize_t)bytes.size()) return s;
    ::close(s);
    return -1;
}

inline bool tell(Ask what) {
    int s = request(what);
    if (s < 0) return false;
    ::close(s);
    return true;
}

#ifdef __APPLE__
inline std::filesystem::path entry() {
    const char* home = std::getenv("HOME");
    return home && *home ? std::filesystem::path(home) / "Library/LaunchAgents/com.gigantua.ccc.background.plist" : std::filesystem::path();
}

struct Escape { const char* text; char plain; };
// The ampersand last: undoing the others must not make new ones.
constexpr Escape ESCAPES[] = { { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' } };
constexpr char PROGRAM[] = "<key>ProgramArguments</key><array><string>", PROGRAM_END[] = "</string>";

inline std::string entryText(const std::string& exe) {
    std::string path;
    for (char c : exe) {
        const char* escaped = nullptr;
        for (const Escape& e : ESCAPES) if (c == e.plain) escaped = e.text;
        if (escaped) path += escaped;
        else path += c;
    }
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n"
           "    <key>Label</key><string>com.gigantua.ccc.background</string>\n"
           "    <key>AssociatedBundleIdentifiers</key><string>com.gigantua.ccc</string>\n"
           "    " + std::string(PROGRAM) + path + PROGRAM_END + "<string>--background</string></array>\n"
           "    <key>RunAtLoad</key><true/>\n"
           "    <key>ProcessType</key><string>Interactive</string>\n"
           "</dict>\n</plist>\n";
}

inline std::string entryProgram(const std::string& text) {
    size_t from = text.find(PROGRAM);
    if (from == std::string::npos) return std::string();
    from += sizeof PROGRAM - 1;
    std::string path = text.substr(from, text.find(PROGRAM_END, from) - from);
    for (const Escape& e : ESCAPES)
        for (size_t at = 0; (at = path.find(e.text, at)) != std::string::npos; ++at) path.replace(at, strlen(e.text), 1, e.plain);
    return path;
}
#else
inline std::filesystem::path entry() {
    std::filesystem::path p = UserSettings::path();
    return p.empty() ? p : p.parent_path().parent_path() / "autostart" / "ccc.desktop";
}

// TryExec holds the plain path. In Exec it is quoted, with the characters escaped that the desktop entry format names.
inline std::string entryText(const std::string& exe) {
    std::string path, quoted;
    for (char c : exe) {
        if (c == '\\') { path += "\\\\"; quoted += "\\\\\\\\"; continue; }
        path += c;
        if (strchr("\"`$", c)) quoted += "\\\\";
        else if (c == '%') quoted += '%';
        quoted += c;
    }
    return "[Desktop Entry]\nType=Application\nName=ccc\nComment=Keeps the background programs of ccc running\n"
           "Exec=\"" + quoted + "\" --background\nTryExec=" + path + "\nIcon=ccc\nTerminal=false\n";
}

inline std::string entryProgram(const std::string& text) {
    std::istringstream in(text);
    std::string path;
    for (std::string l; std::getline(in, l);) {
        // Where desktops turn entries off.
        if (l == "Hidden=true" || l == "X-GNOME-Autostart-enabled=false") return std::string();
        if (l.rfind("TryExec=", 0) != 0) continue;
        path.clear();
        for (size_t i = 8; i < l.size(); ++i) path += l[i] == '\\' && i + 1 < l.size() ? l[++i] : l[i];
    }
    return path;
}
#endif

// The program the entry starts, or empty when nothing starts at login.
inline std::string program() {
    std::ifstream in(entry(), std::ios::binary);
    if (!in) return std::string();
    std::stringstream all;
    all << in.rdbuf();
    return entryProgram(all.str());
}

inline bool set(bool on) {
    std::filesystem::path to = entry();
    std::error_code ec;
    if (to.empty()) return false;
    if (!on) { std::filesystem::remove(to, ec); return !ec; }
    // Linux names a program that an update has replaced like this: the new one is in its place.
    constexpr char DELETED[] = " (deleted)";
    std::string exe = os::selfPath();
    size_t end = exe.size() - (std::min)(exe.size(), sizeof DELETED - 1);
    if (!os::isExecutable(exe) && exe.compare(end, std::string::npos, DELETED) == 0) exe.resize(end);
    sockaddr_un socket;
    if (!os::isExecutable(exe) || !address(socket)) return false;
    std::filesystem::create_directories(to.parent_path(), ec);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out << entryText(exe);
    out.close();
    return !out.fail();
}

inline bool running() { return tell(Ask::STATE); }

inline bool start(const std::string& exe) {
    // With a path too long for its socket it would end at once.
    sockaddr_un socket;
    if (!address(socket)) return false;
    // Not the standard streams of this process: a tab's are its line to the window.
    int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null < 0) return false;
    os::Spawn s;
    s.exe = exe;
    s.cmdline = "\"" + exe + "\" --background";
    s.dir = UserSettings::path().parent_path().string();
    s.in = s.out = s.err = null;
    os::Process p;
    int error = 0;
    bool ok = os::spawn(s, p, error);
    if (ok) os::closeProcess(p);
    ::close(null);
    return ok;
}

inline void stop() { tell(Ask::STOP); }

// Windows look at the time of the settings file, the hidden ccc hears it through its socket.
inline void touch() {
    std::error_code ec;
    std::filesystem::last_write_time(UserSettings::path(), std::filesystem::file_time_type::clock::now(), ec);
}

inline void announce() {
    touch();
    tell(Ask::RELOAD);
}

// For a window, as often as it likes: whether the file has another time than before. Looks at most once a second.
inline bool announced() {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point next;
    static std::filesystem::file_time_type seen;
    static bool first = true;
    if (!first && Clock::now() < next) return false;
    next = Clock::now() + std::chrono::seconds(1);
    std::error_code ec;
    auto time = std::filesystem::last_write_time(UserSettings::path(), ec);
    if (ec) time = {};
    bool changed = !first && time != seen;
    first = false;
    seen = time;
    return changed;
}

}
