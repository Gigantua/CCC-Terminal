#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <mutex>

inline std::mutex frameMutex;
inline std::condition_variable frameSignal;
inline std::atomic<bool> framePending{ false };
inline std::atomic<bool> contentChanged{ true };

constexpr unsigned NO_LIMIT = UINT_MAX;

inline void wakeFrame() {
    if (framePending.exchange(true)) return;
    std::lock_guard<std::mutex> l(frameMutex);
    frameSignal.notify_all();
}

inline void requestFrame() {
    contentChanged = true;
    wakeFrame();
}

inline double secondsNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

constexpr double BLINK_PERIOD = 1.0, BLINK_ON = 0.6;

inline bool blinkPhaseOn(double t) { return std::fmod(t, BLINK_PERIOD) < BLINK_ON; }

inline unsigned millisToBlinkEdge(double t) {
    double phase = std::fmod(t, BLINK_PERIOD);
    double edge = phase < BLINK_ON ? BLINK_ON - phase : BLINK_PERIOD - phase;
    return (unsigned)std::ceil(edge * 1000.0);
}

inline void waitForChange(bool blinking, unsigned limitMs = NO_LIMIT) {
    if (framePending.exchange(false)) return;
    unsigned wait = blinking ? (std::min)(millisToBlinkEdge(secondsNow()), limitMs) : limitMs;
    std::unique_lock<std::mutex> l(frameMutex);
    auto ready = [] { return framePending.load(); };
    if (wait == NO_LIMIT) frameSignal.wait(l, ready);
    else frameSignal.wait_for(l, std::chrono::milliseconds(wait), ready);
    framePending = false;
}

// CCC_TRACE=1: startup milestones on stderr (or the file CCC_TRACE names), in ms since the process was created.
#ifdef _WIN32
#include "../shell/win_compat.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#if !defined(_WIN32)
#include <unistd.h>
#endif

// Milliseconds on a clock shared by all processes: FILETIME on Windows, CLOCK_BOOTTIME elsewhere.
inline double clockMs() {
#ifdef _WIN32
    // The precise clock is Windows 8 and later; the plain one ticks in steps of about 15 ms.
    static const auto precise = winx::proc<void(WINAPI*)(FILETIME*)>(L"kernel32.dll", "GetSystemTimePreciseAsFileTime");
    FILETIME now;
    (precise ? precise : GetSystemTimeAsFileTime)(&now);
    return (double)((unsigned long long)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000.0;
#else
    timespec ts;
#ifdef __linux__
    clock_gettime(CLOCK_BOOTTIME, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}

// When this process was created, on clockMs()'s clock.
inline double processCreatedMs() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    return (double)((unsigned long long)created.dwHighDateTime << 32 | created.dwLowDateTime) / 10000.0;
#elif defined(__linux__)
    FILE* f = fopen("/proc/self/stat", "r");
    if (!f) return clockMs();
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    const char* p = strrchr(buf, ')');
    unsigned long long start = 0;
    for (int field = 2; p && *p; ++p)
        if (*p == ' ' && ++field == 22) { start = strtoull(p + 1, nullptr, 10); break; }
    return start * 1000.0 / sysconf(_SC_CLK_TCK);
#else
    return clockMs();
#endif
}

// Times are ms since the first ccc process was created: the window process passes its start to tabs in CCC_TRACE_T0.
inline void trace(const char* what) {
    static const char* where = getenv("CCC_TRACE");
    if (!where || !*where) return;
    static std::mutex m;
    std::lock_guard<std::mutex> l(m);
    static double t0 = [] {
        const char* given = getenv("CCC_TRACE_T0");
        if (given && *given) return atof(given);
        double t = processCreatedMs();
        char text[64];
        snprintf(text, sizeof(text), "%.3f", t);
#ifdef _WIN32
        _putenv_s("CCC_TRACE_T0", text);
#else
        setenv("CCC_TRACE_T0", text, 1);
#endif
        return t;
    }();
    static FILE* f = strcmp(where, "1") ? fopen(where, "a") : stderr;
    if (!f) return;
    fprintf(f, "%8.2f ms  %s\n", clockMs() - t0, what);
    fflush(f);
}
