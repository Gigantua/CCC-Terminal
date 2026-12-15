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
#include <objbase.h>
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

// True for a W function where shell/thunks9x.h takes the ANSI path: Windows 9x exports most W functions only as
// stubs that fail, so they are not looked up there.
inline bool wideStub(const char* name) {
#if defined(_M_IX86)
    return thunks9x::ansi() && name[std::strlen(name) - 1] == 'W';
#else
    (void)name;
    return false;
#endif
}

// A function of a system DLL, or null when this Windows does not have it.
template <class F> F proc(const wchar_t* dll, const char* name) {
    if (forceXp() || wideStub(name)) return nullptr;
    HMODULE h = systemLibrary(dll);
    return h ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(h, name))) : nullptr;
}

// Windows 95, 98 or Me: no overlapped I/O on files and pipes, no named pipe servers, W functions through the
// thunks in shell/thunks9x.h.
inline bool win9x() { return (GetVersion() & 0x80000000) != 0; }

// A function Windows XP has but Windows 95 may not. CCC_FORCE_XP_PATHS does not hide it.
template <class F> F proc9x(const wchar_t* dll, const char* name) {
    if (wideStub(name)) return nullptr;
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
    // GetTickCount wraps after 49.7 days: count the wraps. A spin lock (XCHG) and not a 64-bit compare-exchange,
    // which a 486 does not have. Reading the tick inside the lock makes a smaller reading a wrap, never a race.
    static std::atomic_flag busy = ATOMIC_FLAG_INIT;
    static DWORD last = 0, wraps = 0;
    while (busy.test_and_set(std::memory_order_acquire)) Sleep(1); // 1, not 0: Windows 9x does not run a lower-priority holder for Sleep(0)
    DWORD now = GetTickCount();
    if (now < last) ++wraps;
    last = now;
    ULONGLONG r = (ULONGLONG)wraps << 32 | now;
    busy.clear(std::memory_order_release);
    return r;
}

// Cancels a read on h. Without CancelIoEx (Windows XP) only I/O this thread started can be cancelled; Windows 9x
// has neither.
inline void cancelIo(HANDLE h, OVERLAPPED* ov) {
    static const auto ex = proc<BOOL(WINAPI*)(HANDLE, OVERLAPPED*)>(L"kernel32.dll", "CancelIoEx");
    static const auto plain = proc9x<BOOL(WINAPI*)(HANDLE)>(L"kernel32.dll", "CancelIo");
    if (ex) ex(h, ov);
    else if (plain) plain(h);
}

// FindFirstFileExW with the faster Windows 7 options (no short names, large fetch) where they exist; FindFirstFileW
// on Windows 9x.
inline HANDLE findFirstFile(const wchar_t* pattern, WIN32_FIND_DATAW* fd, bool shortNames, bool largeFetch) {
    typedef HANDLE(WINAPI * Fn)(LPCWSTR, FINDEX_INFO_LEVELS, void*, FINDEX_SEARCH_OPS, void*, DWORD);
    static const auto fn = proc9x<Fn>(L"kernel32.dll", "FindFirstFileExW");
    if (!fn) return FindFirstFileW(pattern, fd);
    bool basic = atLeast(6, 1);
    return fn(pattern, shortNames || !basic ? FindExInfoStandard : (FINDEX_INFO_LEVELS)1 /* FindExInfoBasic */, fd, FindExSearchNameMatch, nullptr,
              largeFetch && basic ? 2 /* FIND_FIRST_EX_LARGE_FETCH */ : 0);
}

// MoveFileExW. Windows 9x exports it but does not implement it: there MOVEFILE_REPLACE_EXISTING deletes the target
// first, and MoveFileW moves files across drives by itself.
inline BOOL moveFileEx(const wchar_t* from, const wchar_t* to, DWORD flags) {
    if (MoveFileExW(from, to, flags)) return TRUE;
    if (GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) return FALSE;
    if (flags & MOVEFILE_REPLACE_EXISTING) {
        DWORD a = GetFileAttributesW(to);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && _wcsicmp(from, to)) DeleteFileW(to);
    }
    return MoveFileW(from, to);
}

inline DWORD processId(HANDLE process) {
    static const auto fn = proc9x<DWORD(WINAPI*)(HANDLE)>(L"kernel32.dll", "GetProcessId");
    return fn ? fn(process) : 0;
}

inline void setProcessAffinity(HANDLE process, DWORD_PTR mask) {
    static const auto fn = proc9x<BOOL(WINAPI*)(HANDLE, DWORD_PTR)>(L"kernel32.dll", "SetProcessAffinityMask");
    if (fn) fn(process, mask);
}

// How many processes share this console, or 0 when Windows cannot tell (before XP).
inline DWORD consoleProcessCount() {
    static const auto fn = proc9x<DWORD(WINAPI*)(LPDWORD, DWORD)>(L"kernel32.dll", "GetConsoleProcessList");
    DWORD ids[2];
    return fn ? fn(ids, 2) : 0;
}

inline HWND consoleWindow() {
    static const auto fn = proc9x<HWND(WINAPI*)()>(L"kernel32.dll", "GetConsoleWindow");
    return fn ? fn() : nullptr;
}

inline int localeThousandSeparator(wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, LCTYPE, LPWSTR, int)>(L"kernel32.dll", "GetLocaleInfoEx");
    return fn ? fn(nullptr /* LOCALE_NAME_USER_DEFAULT */, LOCALE_STHOUSAND, out, size) : GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, out, size);
}

// Windows 2000 has no invariant locale (LOCALE_INVARIANT is new in XP): there the system locale's upper case.
inline int upperInvariant(const wchar_t* s, int n, wchar_t* out, int size) {
    static const auto fn = proc<int(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, int, LPWSTR, int, void*, void*, LPARAM)>(L"kernel32.dll", "LCMapStringEx");
    if (fn) return fn(L"" /* LOCALE_NAME_INVARIANT */, LCMAP_UPPERCASE, s, n, out, size, nullptr, nullptr, 0);
    int r = LCMapStringW(LOCALE_INVARIANT, LCMAP_UPPERCASE, s, n, out, size);
    return r ? r : LCMapStringW(LOCALE_SYSTEM_DEFAULT, LCMAP_UPPERCASE, s, n, out, size);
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

// --- user32 and ole32 functions newer than Windows 95 ---

inline void allowSetForeground(DWORD pid) {
    static const auto fn = proc9x<BOOL(WINAPI*)(DWORD)>(L"user32.dll", "AllowSetForegroundWindow");
    if (fn) fn(pid);
}

// Flashes the taskbar button until the window comes to the front; one flash without FlashWindowEx.
inline void flashUntilForeground(HWND hwnd) {
    static const auto fn = proc9x<BOOL(WINAPI*)(PFLASHWINFO)>(L"user32.dll", "FlashWindowEx");
    FLASHWINFO f = { sizeof(f), hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
    if (fn) fn(&f);
    else FlashWindow(hwnd, TRUE);
}

// The primary screen, for Windows without multiple-monitor functions.
inline RECT primaryScreen() { return RECT{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) }; }

// True when r is at least partly on a monitor.
inline bool onAMonitor(const RECT& r) {
    static const auto fn = proc9x<HMONITOR(WINAPI*)(LPCRECT, DWORD)>(L"user32.dll", "MonitorFromRect");
    if (fn) return fn(&r, MONITOR_DEFAULTTONULL) != nullptr;
    RECT screen = primaryScreen(), both;
    return IntersectRect(&both, &r, &screen) != FALSE;
}

// The full rectangle of the monitor that has most of the window.
inline bool monitorOf(HWND hwnd, RECT& out) {
    static const auto from = proc9x<HMONITOR(WINAPI*)(HWND, DWORD)>(L"user32.dll", "MonitorFromWindow");
    static const auto info = proc9x<BOOL(WINAPI*)(HMONITOR, LPMONITORINFO)>(L"user32.dll", "GetMonitorInfoW");
    if (!from || !info) { out = primaryScreen(); return true; }
    MONITORINFO mi = { sizeof(mi) };
    if (!info(from(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
    out = mi.rcMonitor;
    return true;
}

// WM_MOUSELEAVE on request; Windows 95 has no TrackMouseEvent (and sends none).
inline void trackMouse(TRACKMOUSEEVENT* t) {
    static const auto fn = proc9x<BOOL(WINAPI*)(LPTRACKMOUSEEVENT)>(L"user32.dll", "TrackMouseEvent");
    if (fn) fn(t);
}

// Layered windows are Windows 2000 and later.
inline bool updateLayeredWindow(HWND hwnd, HDC screen, POINT* at, SIZE* size, HDC memory, POINT* origin, BLENDFUNCTION* blend) {
    static const auto fn = proc9x<BOOL(WINAPI*)(HWND, HDC, POINT*, SIZE*, HDC, POINT*, COLORREF, BLENDFUNCTION*, DWORD)>(L"user32.dll", "UpdateLayeredWindow");
    return fn && fn(hwnd, screen, at, size, memory, origin, 0, blend, ULW_ALPHA);
}

// The character a key makes in the current layout: ToUnicodeEx, else (Windows 9x) ToAscii in the ANSI code page.
inline int keyChar(UINT vk, UINT scan, const BYTE* keys, wchar_t* out, int size) {
    static const auto toUnicode = proc9x<int(WINAPI*)(UINT, UINT, const BYTE*, LPWSTR, int, UINT, HKL)>(L"user32.dll", "ToUnicodeEx");
    static const auto layout = proc9x<HKL(WINAPI*)(DWORD)>(L"user32.dll", "GetKeyboardLayout");
    if (toUnicode && layout) return toUnicode(vk, scan, keys, out, size, 4 /* no keyboard state change, Windows 10 1607 */, layout(0));
    WORD c[2] = {};
    int n = ToAscii(vk, scan, keys, c, 0);
    if (n <= 0) return n;
    char a[2] = { (char)c[0], (char)c[1] };
    return MultiByteToWideChar(CP_ACP, 0, a, n, out, size);
}

// COM, looked up so that ccc does not import ole32.dll: CoInitializeEx is not in Windows 95's ole32 (without DCOM);
// CoInitialize is the apartment-threaded case.
inline HRESULT comInit(DWORD model) {
    static const auto ex = proc9x<HRESULT(WINAPI*)(LPVOID, DWORD)>(L"ole32.dll", "CoInitializeEx");
    static const auto plain = proc9x<HRESULT(WINAPI*)(LPVOID)>(L"ole32.dll", "CoInitialize");
    if (ex) return ex(nullptr, model);
    return model == COINIT_APARTMENTTHREADED && plain ? plain(nullptr) : E_NOTIMPL;
}

inline HRESULT comCreate(REFCLSID cls, REFIID iid, void** out) {
    static const auto fn = proc9x<HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*)>(L"ole32.dll", "CoCreateInstance");
    *out = nullptr;
    return fn ? fn(cls, nullptr, CLSCTX_INPROC_SERVER, iid, out) : E_NOTIMPL;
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
