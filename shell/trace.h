#pragma once
// CCC_TRACE=1: startup milestones on stderr (or appended to the file CCC_TRACE names), in ms since the process was
// created. On Windows the file is opened, written and closed for every line with plain kernel32 calls that Windows 95
// has, so a process that hangs or dies still leaves every line before that point.
#ifdef _WIN32
#include "win_compat.h"
#endif
#include <atomic>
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

// When this process was created, on clockMs()'s clock; now, where the system cannot tell (Windows 9x).
inline double processCreatedMs() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return clockMs();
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

// The CCC_TRACE value ("" when unset), read once without the C runtime's environment copy.
inline const char* traceTarget() {
    static char where[260];
    static bool read = false;
    if (!read) {
#ifdef _WIN32
        DWORD n = GetEnvironmentVariableA("CCC_TRACE", where, sizeof(where));
        if (n >= sizeof(where)) n = 0;
        where[n] = 0;
#else
        const char* v = getenv("CCC_TRACE");
        snprintf(where, sizeof(where), "%s", v ? v : "");
#endif
        read = true;
    }
    return where;
}

// Times are ms since the first ccc process was created: the window process passes its start to tabs in CCC_TRACE_T0.
inline void trace(const char* what) {
    const char* where = traceTarget();
    if (!*where) return;
    // A spin lock: trace must work even when the C++ library's mutex is what hangs.
    static std::atomic_flag busy = ATOMIC_FLAG_INIT;
    while (busy.test_and_set(std::memory_order_acquire)) {
#ifdef _WIN32
        Sleep(1);
#endif
    }
    static double t0 = [] {
        char given[64];
#ifdef _WIN32
        DWORD n = GetEnvironmentVariableA("CCC_TRACE_T0", given, sizeof(given));
        if (n && n < sizeof(given)) return atof(given);
#else
        if (const char* g = getenv("CCC_TRACE_T0")) return atof(g);
#endif
        double t = processCreatedMs();
        snprintf(given, sizeof(given), "%.3f", t);
#ifdef _WIN32
        SetEnvironmentVariableA("CCC_TRACE_T0", given);
        _putenv_s("CCC_TRACE_T0", given);
#else
        setenv("CCC_TRACE_T0", given, 1);
#endif
        return t;
    }();
    char line[512];
    int n = snprintf(line, sizeof(line), "%8.2f ms  %s\n", clockMs() - t0, what);
    if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
#ifdef _WIN32
    if (!strcmp(where, "1")) {
        DWORD w;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, (DWORD)n, &w, nullptr);
    }
    else {
        HANDLE f = CreateFileA(where, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w;
            SetFilePointer(f, 0, nullptr, FILE_END);
            WriteFile(f, line, (DWORD)n, &w, nullptr);
            CloseHandle(f);
        }
    }
#else
    static FILE* f = strcmp(where, "1") ? fopen(where, "a") : stderr;
    if (f) {
        fwrite(line, 1, (size_t)n, f);
        fflush(f);
    }
#endif
    busy.clear(std::memory_order_release);
}
