#pragma once
#include "autostart.h"
#include "environment_id.h"
#include "handoff.h"

// The hidden ccc (`ccc --background`, started at login): it has no window to see and keeps the user's background programs
// running for every ccc window. A window that needs one asks for it and gets it like a tab from another window. Windows that
// cannot use it keep their own set: one run as administrator, one of another build of ccc, or one whose environment is not
// the login's (started from a developer prompt, say), where the programs would have the wrong variables.
namespace background {

enum Answer : int { NOBODY = 0, READY = 1, OTHER_BUILD = 2, OTHER_ENVIRONMENT = 3 };

// Both sides must speak the same protocol, and so must the tab that moves.
inline uint32_t build() { return environmentid::hash(__DATE__ " " __TIME__, (uint32_t)sizeof(void*)); }

}

#ifdef _WIN32
#include "background_win32.h"
#else
#include "background_posix.h"
#endif

namespace background {

inline bool take(const std::string& command, TabHandoff& h) {
    ask(command, h);
    return h.in != os::NO_HANDLE;
}

// Whether this window takes its background programs from the hidden ccc. A window that opens also starts it when it should
// run but does not, and replaces one of an older build after an update. The new one tells the windows when it is ready.
inline bool usable(bool opening) {
    if (!autostart::supported() || foreign()) return false;
    TabHandoff none;
    Answer a = ask(std::string(), none);
    if (!opening || a == READY || a == OTHER_ENVIRONMENT) return a == READY;
    std::string exe = autostart::program();
    bool own = !exe.empty() && ccc::ieq(exe, os::selfPath());
    if (exe.empty() || (a == OTHER_BUILD && !own)) return false;
    return autostart::start(exe) && own;
}

}
