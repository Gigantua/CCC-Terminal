#pragma once
// Windows API compatibility in one place.
// 1. Declarations that older SDKs (the 7.1A SDK of the Windows XP toolset) do not have.
// 2. Newer Windows functions, looked up at run time, with fallbacks for systems that lack them.
//    The environment variable CCC_FORCE_XP_PATHS=1 makes every lookup fail, to test the fallbacks.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif
#ifndef ENABLE_LVB_GRID_WORLDWIDE
#define ENABLE_LVB_GRID_WORLDWIDE 0x0010
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef SM_CXPADDEDBORDER
#define SM_CXPADDEDBORDER 92
#endif

namespace winx {

// True when CCC_FORCE_XP_PATHS=1: act as if every newer API (and DirectWrite) were missing.
inline bool forceXp() {
    static const bool force = [] {
        wchar_t v[8];
        DWORD n = GetEnvironmentVariableW(L"CCC_FORCE_XP_PATHS", v, 8);
        return n == 1 && v[0] == L'1';
    }();
    return force;
}

// A system DLL by its full path in the system directory (no search of the program directory or PATH).
inline HMODULE systemLibrary(const wchar_t* name) {
    if (HMODULE h = GetModuleHandleW(name)) return h;
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n + 2 + wcslen(name) >= MAX_PATH) return nullptr;
    path[n] = L'\\';
    wcscpy(path + n + 1, name);
    return LoadLibraryW(path);
}

// A function of a system DLL, or null when this Windows does not have it.
template <class F> F proc(const wchar_t* dll, const char* name) {
    if (forceXp()) return nullptr;
    HMODULE h = systemLibrary(dll);
    return h ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(h, name))) : nullptr;
}

// The Windows version (6.1 is Windows 7), from RtlGetVersion so no manifest can hide it.
// Reports 5.1 under CCC_FORCE_XP_PATHS.
inline bool atLeast(DWORD major, DWORD minor) {
    static const DWORD version = [] {
        if (forceXp()) return (DWORD)0x0501;
        typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW*);
        OSVERSIONINFOW v = {};
        v.dwOSVersionInfoSize = sizeof(v);
        auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
        if (!fn || fn(&v) != 0) return (DWORD)0x0501;
        return (DWORD)(v.dwMajorVersion << 8 | v.dwMinorVersion);
    }();
    return version >= (major << 8 | minor);
}

// --- kernel32 ---

inline ULONGLONG tickCount64() {
    static const auto fn = proc<ULONGLONG(WINAPI*)()>(L"kernel32.dll", "GetTickCount64");
    if (fn) return fn();
    // GetTickCount wraps after 49.7 days: count the wraps. A reading a little older than the last one is a race
    // between threads, not a wrap.
    static std::atomic<uint64_t> last{ 0 };
    uint64_t prev = last.load();
    for (;;) {
        DWORD now = GetTickCount(), low = (DWORD)prev;
        if (now < low && low - now < 0x10000000u) return prev;
        uint64_t next = ((prev >> 32) + (now < low ? 1 : 0)) << 32 | now;
        if (last.compare_exchange_weak(prev, next)) return next;
    }
}

// Cancels a read on h. Without CancelIoEx (Windows XP) only I/O this thread started can be cancelled.
inline void cancelIo(HANDLE h, OVERLAPPED* ov) {
    static const auto fn = proc<BOOL(WINAPI*)(HANDLE, OVERLAPPED*)>(L"kernel32.dll", "CancelIoEx");
    if (fn) fn(h, ov);
    else CancelIo(h);
}

// FindFirstFileExW with the faster Windows 7 options (no short names, large fetch) where they exist.
inline HANDLE findFirstFile(const wchar_t* pattern, WIN32_FIND_DATAW* fd, bool shortNames, bool largeFetch) {
    bool basic = atLeast(6, 1);
    return FindFirstFileExW(pattern, shortNames || !basic ? FindExInfoStandard : (FINDEX_INFO_LEVELS)1 /* FindExInfoBasic */, fd, FindExSearchNameMatch, nullptr,
                            largeFetch && basic ? 2 /* FIND_FIRST_EX_LARGE_FETCH */ : 0);
}

inline int localeThousandSeparator(wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, LCTYPE, LPWSTR, int)>(L"kernel32.dll", "GetLocaleInfoEx");
    return fn ? fn(nullptr /* LOCALE_NAME_USER_DEFAULT */, LOCALE_STHOUSAND, out, size) : GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, out, size);
}

inline int upperInvariant(const wchar_t* s, int n, wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, int, LPWSTR, int, void*, void*, LPARAM)>(L"kernel32.dll", "LCMapStringEx");
    return fn ? fn(L"" /* LOCALE_NAME_INVARIANT */, LCMAP_UPPERCASE, s, n, out, size, nullptr, nullptr, 0)
              : LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, s, n, out, size);
}

inline int userDate(DWORD flags, const SYSTEMTIME* t, wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, DWORD, const SYSTEMTIME*, LPCWSTR, LPWSTR, int, LPCWSTR)>(L"kernel32.dll", "GetDateFormatEx");
    return fn ? fn(nullptr, flags, t, nullptr, out, size, nullptr) : GetDateFormatW(LOCALE_USER_DEFAULT, flags, t, nullptr, out, size);
}

inline int userTime(DWORD flags, const SYSTEMTIME* t, wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, DWORD, const SYSTEMTIME*, LPCWSTR, LPWSTR, int)>(L"kernel32.dll", "GetTimeFormatEx");
    return fn ? fn(nullptr, flags, t, nullptr, out, size) : GetTimeFormatW(LOCALE_USER_DEFAULT, flags, t, nullptr, out, size);
}

inline ULONG highestNumaNode() {
    static const auto fn = proc<BOOL(WINAPI*)(ULONG*)>(L"kernel32.dll", "GetNumaHighestNodeNumber");
    ULONG h = 0;
    if (fn) fn(&h);
    return h;
}

// PROCESS_QUERY_LIMITED_INFORMATION is Windows Vista and later.
inline HANDLE openProcess(DWORD access, DWORD pid) {
    const DWORD LIMITED = 0x1000;
    HANDLE h = OpenProcess(atLeast(6, 0) ? access : access & ~LIMITED, FALSE, pid);
    if (!h && (access & LIMITED)) h = OpenProcess((access & ~LIMITED) | PROCESS_QUERY_INFORMATION, FALSE, pid);
    return h;
}

// A process/thread attribute list for STARTUPINFOEX, Windows Vista and later. get() is null when there is none.
class AttributeList {
public:
    explicit AttributeList(DWORD count) {
        if (!init || !update || !remove) return;
        SIZE_T size = 0;
        init(nullptr, count, 0, &size);
        buffer = static_cast<char*>(std::malloc(size));
        if (buffer && init(buffer, count, 0, &size)) ready = true;
    }
    ~AttributeList() { if (ready) remove(buffer); std::free(buffer); }
    AttributeList(const AttributeList&) = delete;
    AttributeList& operator=(const AttributeList&) = delete;
    bool set(DWORD_PTR attribute, void* value, SIZE_T size) { return ready && update(buffer, 0, attribute, value, size, nullptr, nullptr); }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return ready ? reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer) : nullptr; }
private:
    typedef BOOL(WINAPI * InitFn)(void*, DWORD, DWORD, SIZE_T*);
    typedef BOOL(WINAPI * UpdateFn)(void*, DWORD, DWORD_PTR, void*, SIZE_T, void*, SIZE_T*);
    typedef void(WINAPI * DeleteFn)(void*);
    InitFn init = proc<InitFn>(L"kernel32.dll", "InitializeProcThreadAttributeList");
    UpdateFn update = proc<UpdateFn>(L"kernel32.dll", "UpdateProcThreadAttribute");
    DeleteFn remove = proc<DeleteFn>(L"kernel32.dll", "DeleteProcThreadAttributeList");
    char* buffer = nullptr;
    bool ready = false;
};

// --- advapi32 ---

// RegGetValueW (Windows Vista; on XP only in the 64-bit edition), or the same done with RegQueryValueExW.
inline LONG regGetValue(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD flags, DWORD* type, void* data, DWORD* bytes) {
    static const auto fn = proc<LONG(WINAPI*)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD)>(L"advapi32.dll", "RegGetValueW");
    if (fn) return fn(root, sub, name, flags, type, data, bytes);
    HKEY key = root;
    if (sub && *sub) {
        LONG r = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &key);
        if (r != ERROR_SUCCESS) return r;
    }
    DWORD t = 0, size = data && bytes ? *bytes : 0;
    LONG r = RegQueryValueExW(key, name, nullptr, &t, static_cast<BYTE*>(data), data ? &size : nullptr);
    bool text = t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ;
    if (r == ERROR_SUCCESS || r == ERROR_MORE_DATA) {
        // The RRF_RT_* bit of the value's type.
        DWORD bit = t == REG_SZ ? 0x02 : t == REG_EXPAND_SZ ? 0x04 : t == REG_BINARY ? 0x08 : t == REG_DWORD ? 0x10 : t == REG_MULTI_SZ ? 0x20 : t == REG_QWORD ? 0x40 : 0;
        if (!(flags & bit)) r = ERROR_UNSUPPORTED_TYPE;
    }
    if (r == ERROR_SUCCESS && data && text) {
        // Strings come back terminated, as RegGetValueW returns them.
        wchar_t* w = static_cast<wchar_t*>(data);
        DWORD chars = size / sizeof(wchar_t);
        if (!chars || w[chars - 1] != 0) {
            if ((chars + 1) * sizeof(wchar_t) <= *bytes) { w[chars] = 0; size = (chars + 1) * sizeof(wchar_t); }
            else r = ERROR_MORE_DATA;
        }
        if (r == ERROR_SUCCESS && t == REG_EXPAND_SZ && !(flags & 0x10000000 /* RRF_NOEXPAND */)) {
            DWORD room = *bytes / sizeof(wchar_t);
            if (wchar_t* copy = static_cast<wchar_t*>(std::malloc(size))) {
                std::memcpy(copy, w, size);
                DWORD n = ExpandEnvironmentStringsW(copy, w, room);
                std::free(copy);
                if (!n || n > room) r = ERROR_MORE_DATA;
                else size = n * sizeof(wchar_t);
            }
            t = REG_SZ;
        }
    }
    if (bytes) *bytes = size;
    if (type) *type = t;
    if (key != root) RegCloseKey(key);
    return r;
}

// RegDeleteTreeW (Windows Vista), or the same done key by key.
inline LONG regDeleteTree(HKEY root, const wchar_t* sub) {
    static const auto fn = proc<LONG(WINAPI*)(HKEY, LPCWSTR)>(L"advapi32.dll", "RegDeleteTreeW");
    if (fn) return fn(root, sub);
    HKEY key;
    LONG r = RegOpenKeyExW(root, sub, 0, KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | DELETE, &key);
    if (r != ERROR_SUCCESS) return r;
    wchar_t child[256];
    for (;;) {
        DWORD n = 256;
        if (RegEnumKeyExW(key, 0, child, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        if (regDeleteTree(key, child) != ERROR_SUCCESS) break;
    }
    RegCloseKey(key);
    return RegDeleteKeyW(root, sub);
}

// --- user32 and dwmapi: DPI and window frame helpers, plain or no-ops on older Windows ---

// Per-monitor DPI awareness (Windows 10), else system DPI awareness (Windows Vista), else nothing (XP).
inline void becomeDpiAware() {
    static const auto perMonitor = proc<BOOL(WINAPI*)(HANDLE)>(L"user32.dll", "SetProcessDpiAwarenessContext");
    if (perMonitor && perMonitor((HANDLE)(INT_PTR)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */)) return;
    static const auto system = proc<BOOL(WINAPI*)()>(L"user32.dll", "SetProcessDPIAware");
    if (system) system();
}

inline UINT systemDpi() {
    static const auto fn = proc<UINT(WINAPI*)()>(L"user32.dll", "GetDpiForSystem");
    if (fn) return fn();
    HDC dc = GetDC(nullptr);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return dpi > 0 ? (UINT)dpi : 96;
}

inline UINT windowDpi(HWND hwnd) {
    static const auto fn = proc<UINT(WINAPI*)(HWND)>(L"user32.dll", "GetDpiForWindow");
    UINT dpi = fn ? fn(hwnd) : 0;
    return dpi ? dpi : systemDpi();
}

inline BOOL adjustWindowRect(RECT* r, DWORD style, DWORD exStyle, UINT dpi) {
    static const auto fn = proc<BOOL(WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT)>(L"user32.dll", "AdjustWindowRectExForDpi");
    return fn ? fn(r, style, FALSE, exStyle, dpi) : AdjustWindowRectEx(r, style, FALSE, exStyle);
}

inline int systemMetric(int index, UINT dpi) {
    static const auto fn = proc<int(WINAPI*)(int, UINT)>(L"user32.dll", "GetSystemMetricsForDpi");
    return fn ? fn(index, dpi) : GetSystemMetrics(index);
}

// DWM window attributes (dwmapi.dll is Windows Vista and later).
enum : DWORD { DWM_TRANSITIONS_FORCEDISABLED = 3, DWM_CLOAKED = 14, DWM_USE_IMMERSIVE_DARK_MODE = 20 };

inline HRESULT dwmSetAttribute(HWND hwnd, DWORD attribute, const void* value, DWORD size) {
    static const auto fn = proc<HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD)>(L"dwmapi.dll", "DwmSetWindowAttribute");
    return fn ? fn(hwnd, attribute, value, size) : E_NOTIMPL;
}

inline HRESULT dwmGetAttribute(HWND hwnd, DWORD attribute, void* value, DWORD size) {
    static const auto fn = proc<HRESULT(WINAPI*)(HWND, DWORD, void*, DWORD)>(L"dwmapi.dll", "DwmGetWindowAttribute");
    return fn ? fn(hwnd, attribute, value, size) : E_NOTIMPL;
}

inline void dwmFlush() {
    static const auto fn = proc<HRESULT(WINAPI*)()>(L"dwmapi.dll", "DwmFlush");
    if (fn) fn();
}

// True when the desktop compositor draws window frames: always on Windows 8 and later; on Vista and 7 only with
// Aero; never on XP. Without it, Windows paints the caption and borders itself, inside the window.
inline bool dwmComposited() {
    static const auto fn = proc<HRESULT(WINAPI*)(BOOL*)>(L"dwmapi.dll", "DwmIsCompositionEnabled");
    BOOL on = FALSE;
    return fn && SUCCEEDED(fn(&on)) && on;
}

// Turn off visual styles for one window (uxtheme.dll is XP and later), so no themed frame or rounded window region.
inline void unthemeWindow(HWND hwnd) {
    static const auto fn = proc<HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR)>(L"uxtheme.dll", "SetWindowTheme");
    if (fn) fn(hwnd, L"", L"");
}

}
