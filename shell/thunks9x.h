#pragma once
// Windows 95 support for the 32-bit build, in the way of YY-Thunks: this file defines import symbols itself.
//
// 1. kernel32 functions that the static C runtime (and the C++ library) import but Windows 95 does not export.
//    For each, __imp__Name@N is defined here as a pointer to a thunk, so the linker takes it instead of the one in
//    kernel32.lib and Windows 95 finds nothing missing when it loads ccc. A thunk calls the real function when
//    kernel32 has it and emulates it otherwise.
// 2. Every Unicode (W) function ccc and the C runtime import, from kernel32, advapi32, user32, gdi32, shell32 and
//    mpr. Windows 95, 98 and Me export most W functions only as stubs that fail. On NT a thunk calls the real W
//    function; on 9x it converts the strings to the ANSI code page and calls the A function. This works for the
//    delay-loaded DLLs too: the linker then takes no import of the W function at all. The window (a class
//    registered as ANSI, with a wrapper procedure that turns text messages into Unicode) is in part 3.
//    With CCC_FORCE_9X_THUNKS=1 the thunks take their 9x path on NT as well, to test it.
// 3. The window: classes, messages and the message loop on 9x.
// 4. The C++ library's mutex and condition variable (_Mtx_*, _Cnd_*). The library's own pick, on Windows before
//    Vista, is the Concurrency Runtime, which needs timer queues, SLists and more that Windows 95 lacks. These
//    are a counter with a semaphore (mutex) and a waiter list with an event per wait (condition variable), the
//    same on every Windows, built only on functions Windows 95 has.
//
// W functions that Windows 95 implements itself stay imported: MessageBoxW, TextOutW and GetTextExtentPoint32W.
//
// Only for 32-bit x86 Windows; compiled into main.cpp (the program is one translation unit).
#if defined(_WIN32) && defined(_M_IX86)

// The C runtime also calls IsProcessorFeaturePresent directly (not through __imp_), which would pull kernel32's
// import entry in: so this file defines that name too, and hides the SDK's declaration of it.
#define IsProcessorFeaturePresent IsProcessorFeaturePresent_sdk
#include <windows.h>
#undef IsProcessorFeaturePresent
#include <shellapi.h>
#include <winnetwk.h>
#include <intrin.h>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <thr/xthreads.h>
#include <thr/xtimec.h>

// --- 1. kernel32 thunks ---

namespace thunks9x {

inline bool win9x() { return (GetVersion() & 0x80000000) != 0; }

// True when the W thunks take their ANSI path: on Windows 9x, or with CCC_FORCE_9X_THUNKS=1.
inline bool ansi() {
    static int on = -1;
    if (on < 0) {
        char v[4];
        on = win9x() || (GetEnvironmentVariableA("CCC_FORCE_9X_THUNKS", v, sizeof v) == 1 && v[0] == '1');
    }
    return on != 0;
}

// A system DLL, loaded from the system directory.
inline HMODULE systemDll(const char* dll) {
    if (HMODULE h = GetModuleHandleA(dll)) return h;
    char path[MAX_PATH + 16];
    UINT n = GetSystemDirectoryA(path, MAX_PATH);
    if (!n || n >= MAX_PATH) return nullptr;
    path[n] = '\\';
    lstrcpyA(path + n + 1, dll);
    return LoadLibraryA(path);
}

// The real function, or null when the DLL lacks it. Cached; a race only looks it up twice. On the ANSI path W
// functions are never looked up: Windows 9x exports most of them only as stubs that fail.
inline void* real(void* volatile* slot, const char* dll, const char* name) {
    void* p = *slot;
    if (!p) {
        bool stub = ansi() && name[lstrlenA(name) - 1] == 'W';
        HMODULE h = stub ? nullptr : systemDll(dll);
        p = h ? reinterpret_cast<void*>(GetProcAddress(h, name)) : nullptr;
        *slot = p ? p : reinterpret_cast<void*>(1);
    }
    return p == reinterpret_cast<void*>(1) ? nullptr : p;
}

}

#define THUNK9X_STR2(x) #x
#define THUNK9X_STR(x) THUNK9X_STR2(x)

// Defines thunk ccc9x_Name and the import pointer __imp__Name@size for a function of dll. "body" emulates the
// function; the parameters are in scope by name.
#define THUNK9X_IN(dll, ret, name, size, params, args, ...)                                                    \
    static void* volatile ccc9x_real_##name;                                                                     \
    extern "C" ret WINAPI ccc9x_##name params {                                                                  \
        typedef ret(WINAPI * Fn) params;                                                                         \
        if (Fn f = reinterpret_cast<Fn>(thunks9x::real(&ccc9x_real_##name, dll, #name))) return f args;          \
        __VA_ARGS__                                                                                              \
    }                                                                                                            \
    __pragma(warning(suppress : 4483)) extern "C" __declspec(selectany) void const* const __identifier(          \
        THUNK9X_STR(_imp__##name@size)) = reinterpret_cast<void const*>(&ccc9x_##name);

#define THUNK9X(ret, name, size, params, args, ...) THUNK9X_IN("kernel32.dll", ret, name, size, params, args, __VA_ARGS__)

// Pointer encoding is a hardening measure; without it the pointer stays as it is.
THUNK9X(PVOID, EncodePointer, 4, (PVOID p), (p), { return p; })
THUNK9X(PVOID, DecodePointer, 4, (PVOID p), (p), { return p; })

THUNK9X(BOOL, IsDebuggerPresent, 0, (), (), { return FALSE; })

// The C runtime builds wmain's arguments from GetCommandLineW, which Windows 9x does not implement: convert the ANSI
// command line instead.
THUNK9X(LPWSTR, GetCommandLineW, 0, (), (), {
    static LPWSTR converted = nullptr;
    if (!converted) {
        LPCSTR a = GetCommandLineA();
        int n = MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0);
        LPWSTR w = static_cast<LPWSTR>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n > 0 ? n : 1) * sizeof(WCHAR)));
        if (w && n > 0) MultiByteToWideChar(CP_ACP, 0, a, -1, w, n);
        converted = w;
    }
    return converted ? converted : const_cast<LPWSTR>(L"");
})

// No SSE2 and friends: the C runtime then takes its plain x86 paths (and never runs CPUID, which a 486 may lack).
THUNK9X(BOOL, IsProcessorFeaturePresent, 4, (DWORD feature), (feature), {
    (void)feature;
    return FALSE;
})
extern "C" BOOL WINAPI IsProcessorFeaturePresent(DWORD feature) { return ccc9x_IsProcessorFeaturePresent(feature); }

THUNK9X(BOOL, InitializeCriticalSectionAndSpinCount, 8, (LPCRITICAL_SECTION cs, DWORD spin), (cs, spin), {
    (void)spin;
    InitializeCriticalSection(cs);
    return TRUE;
})

THUNK9X(void, GetNativeSystemInfo, 4, (LPSYSTEM_INFO info), (info), { GetSystemInfo(info); })

THUNK9X(BOOL, SwitchToThread, 0, (), (), {
    Sleep(0);
    return TRUE;
})

THUNK9X(BOOL, GetFileSizeEx, 8, (HANDLE h, PLARGE_INTEGER size), (h, size), {
    DWORD high = 0;
    SetLastError(NO_ERROR);
    DWORD low = GetFileSize(h, &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return FALSE;
    size->LowPart = low;
    size->HighPart = (LONG)high;
    return TRUE;
})

THUNK9X(BOOL, SetFilePointerEx, 20, (HANDLE h, LARGE_INTEGER distance, PLARGE_INTEGER position, DWORD method), (h, distance, position, method), {
    LONG high = distance.HighPart;
    SetLastError(NO_ERROR);
    DWORD low = SetFilePointer(h, (LONG)distance.LowPart, &high, method);
    if (low == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) return FALSE;
    if (position) {
        position->LowPart = low;
        position->HighPart = high;
    }
    return TRUE;
})

// Windows 95's FindFirstFileExW is missing; FindFirstFileW (its thunk below) gives the standard data.
THUNK9X(HANDLE, FindFirstFileExW, 24, (LPCWSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags),
        (name, level, data, op, filter, flags), {
            (void)level, (void)op, (void)filter, (void)flags;
            return FindFirstFileW(name, static_cast<WIN32_FIND_DATAW*>(data));
        })

// Windows 9x exports MoveFileExW but answers ERROR_CALL_NOT_IMPLEMENTED; MoveFileW moves files across drives.
THUNK9X(BOOL, MoveFileExW, 12, (LPCWSTR from, LPCWSTR to, DWORD flags), (from, to, flags), {
    if (to && (flags & MOVEFILE_REPLACE_EXISTING)) {
        DWORD a = GetFileAttributesW(to);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && lstrcmpiW(from, to)) DeleteFileW(to);
    }
    return to ? MoveFileW(from, to) : DeleteFileW(from);
})

THUNK9X(BOOL, CreateHardLinkW, 12, (LPCWSTR link, LPCWSTR target, LPSECURITY_ATTRIBUTES sa), (link, target, sa), {
    (void)link, (void)target, (void)sa;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
})

// The module containing an address or with a name; the reference count is raised as Windows would, by loading it.
THUNK9X(BOOL, GetModuleHandleExW, 12, (DWORD flags, LPCWSTR name, HMODULE* module), (flags, name, module), {
    if (!module) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HMODULE h = nullptr;
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        MEMORY_BASIC_INFORMATION m;
        if (VirtualQuery(name, &m, sizeof(m))) h = static_cast<HMODULE>(m.AllocationBase);
    }
    else h = GetModuleHandleW(name);
    if (h && !(flags & (GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT | GET_MODULE_HANDLE_EX_FLAG_PIN))) {
        wchar_t path[MAX_PATH];
        if (GetModuleFileNameW(h, path, MAX_PATH)) LoadLibraryW(path);
    }
    *module = h;
    if (!h) SetLastError(ERROR_MOD_NOT_FOUND);
    return h != nullptr;
})

// SLists: a singly linked stack. The real ones use CMPXCHG8B; here one lock (XCHG) guards every list, which is
// enough because on Windows 95 every caller comes through these thunks.
namespace thunks9x {
inline volatile long slistLock = 0;
struct SListGuard {
    SListGuard() {
        while (_InterlockedExchange(&slistLock, 1)) Sleep(1);
    }
    ~SListGuard() { _InterlockedExchange(&slistLock, 0); }
};
}

THUNK9X(void, InitializeSListHead, 4, (PSLIST_HEADER head), (head), {
    head->Alignment = 0;
})

THUNK9X(PSLIST_ENTRY, InterlockedPushEntrySList, 8, (PSLIST_HEADER head, PSLIST_ENTRY entry), (head, entry), {
    thunks9x::SListGuard g;
    PSLIST_ENTRY first = head->Next.Next;
    entry->Next = first;
    head->Next.Next = entry;
    ++head->Depth;
    ++head->Sequence;
    return first;
})

THUNK9X(PSLIST_ENTRY, InterlockedPopEntrySList, 4, (PSLIST_HEADER head), (head), {
    thunks9x::SListGuard g;
    PSLIST_ENTRY first = head->Next.Next;
    if (first) {
        head->Next.Next = first->Next;
        --head->Depth;
        ++head->Sequence;
    }
    return first;
})

THUNK9X(PSLIST_ENTRY, InterlockedFlushSList, 4, (PSLIST_HEADER head), (head), {
    thunks9x::SListGuard g;
    PSLIST_ENTRY first = head->Next.Next;
    head->Next.Next = nullptr;
    head->Depth = 0;
    return first;
})

THUNK9X(USHORT, QueryDepthSList, 4, (PSLIST_HEADER head), (head), {
    thunks9x::SListGuard g;
    return head->Depth;
})

// --- 2. W functions: the real ones on NT, through the A functions on 9x ---

namespace thunks9x {

// Memory from the process heap, zeroed; usable before the C runtime is up.
template <class T> struct Buffer {
    T* p;
    explicit Buffer(size_t n) : p(static_cast<T*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n ? n : 1) * sizeof(T)))) {}
    ~Buffer() { if (p) HeapFree(GetProcessHeap(), 0, p); }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
};

// A string converted from one encoding to the other, null when the source is null. len is its length in units,
// without the terminating null that always follows. n < 0 takes the source up to its null.
template <class From, class To> class Converted {
public:
    explicit Converted(const From* s, int n = -1, UINT cp = CP_ACP) {
        if (!s) return;
        if (n < 0) for (n = 0; s[n]; ++n) {}
        int need = n ? convert(cp, s, n, nullptr, 0) : 0;
        p = need < SMALL ? inPlace : static_cast<To*>(HeapAlloc(GetProcessHeap(), 0, (need + 1) * sizeof(To)));
        if (!p) p = inPlace, need = 0;
        len = need ? convert(cp, s, n, p, need) : 0;
        p[len] = 0;
    }
    ~Converted() { if (p && p != inPlace) HeapFree(GetProcessHeap(), 0, p); }
    Converted(const Converted&) = delete;
    Converted& operator=(const Converted&) = delete;
    operator To*() const { return p; }
    int len = 0;

private:
    static constexpr int SMALL = MAX_PATH * 2;
    To* p = nullptr;
    To inPlace[SMALL];
    static int convert(UINT cp, const WCHAR* s, int n, char* out, int size) { return WideCharToMultiByte(cp, 0, s, n, out, size, nullptr, nullptr); }
    static int convert(UINT cp, const char* s, int n, WCHAR* out, int size) { return MultiByteToWideChar(cp, 0, s, n, out, size); }
};
typedef Converted<WCHAR, char> Ansi;
typedef Converted<char, WCHAR> Wide;

// A resource name or class name: an atom or number stays as it is.
inline LPCSTR orId(LPCWSTR w, const Ansi& a) { return IS_INTRESOURCE(w) ? reinterpret_cast<LPCSTR>(w) : static_cast<LPCSTR>(a); }
inline LPCWSTR text(LPCWSTR w) { return IS_INTRESOURCE(w) ? nullptr : w; }

// An ANSI result of n bytes into a W buffer of size units, as most W functions return it: the length without the
// null when it fits, else the size needed with the null.
inline DWORD putW(LPCSTR a, int n, LPWSTR out, DWORD size, UINT cp = CP_ACP) {
    Wide w(a, n, cp);
    if (!out || (DWORD)w.len >= size) return (DWORD)w.len + 1;
    memcpy(out, (LPWSTR)w, (w.len + 1) * sizeof(WCHAR));
    return (DWORD)w.len;
}

// The same, cut to fit (as GetModuleFileName and GetClassName do): the length copied, without the null.
inline int copyW(LPCSTR a, int n, LPWSTR out, int size, UINT cp = CP_ACP) {
    if (!out || size <= 0) return 0;
    Wide w(a, n, cp);
    int k = w.len < size ? w.len : size - 1;
    memcpy(out, (LPWSTR)w, k * sizeof(WCHAR));
    out[k] = 0;
    return k;
}

// One character between UTF-16 and the code page; a DBCS character is two bytes.
inline WCHAR charW(const char* s, int n, UINT cp = CP_ACP) {
    WCHAR c = 0;
    return MultiByteToWideChar(cp, 0, s, n, &c, 1) == 1 ? c : L'?';
}
inline int charA(WCHAR c, char* s, UINT cp = CP_ACP) {
    int n = WideCharToMultiByte(cp, 0, &c, 1, s, 2, nullptr, nullptr);
    if (n <= 0) s[0] = '?', n = 1;
    return n;
}

// Windows 2000's invariant locale, which Windows 9x does not know.
inline LCID lcidA(LCID id) { return id == LOCALE_INVARIANT ? LOCALE_SYSTEM_DEFAULT : id; }

inline void findDataW(const WIN32_FIND_DATAA& a, WIN32_FIND_DATAW* w) {
    memcpy(w, &a, offsetof(WIN32_FIND_DATAA, cFileName));
    copyW(a.cFileName, -1, w->cFileName, MAX_PATH);
    copyW(a.cAlternateFileName, -1, w->cAlternateFileName, 14);
}

// UTF-8, which Windows 95's MultiByteToWideChar and WideCharToMultiByte lack (Windows 98 has it). Invalid bytes
// become U+FFFD, as on Windows Vista and later.
inline int utf8ToWide(DWORD flags, LPCCH s, int n, LPWSTR out, int size) {
    if (n < 0) n = lstrlenA(s) + 1;
    const BYTE* b = reinterpret_cast<const BYTE*>(s);
    int count = 0;
    for (int i = 0; i < n;) {
        unsigned c = b[i];
        int len = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        int k = 1;
        if (len > 1) {
            c &= len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07;
            for (; k < len && i + k < n && (b[i + k] & 0xC0) == 0x80; ++k) c = c << 6 | (b[i + k] & 0x3F);
        }
        bool ok = len && k == len && !(len == 3 && (c < 0x800 || (c >= 0xD800 && c < 0xE000))) && !(len == 4 && (c < 0x10000 || c > 0x10FFFF));
        if (!ok) {
            if (flags & MB_ERR_INVALID_CHARS) {
                SetLastError(ERROR_NO_UNICODE_TRANSLATION);
                return 0;
            }
            c = 0xFFFD;
        }
        i += k;
        int units = c >= 0x10000 ? 2 : 1;
        if (size) {
            if (count + units > size) {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return 0;
            }
            if (units == 2) {
                out[count] = (WCHAR)(0xD800 + ((c - 0x10000) >> 10));
                out[count + 1] = (WCHAR)(0xDC00 + (c & 0x3FF));
            }
            else out[count] = (WCHAR)c;
        }
        count += units;
    }
    return count;
}

inline int wideToUtf8(LPCWCH s, int n, LPSTR out, int size) {
    if (n < 0) n = (int)wcslen(s) + 1;
    int count = 0;
    for (int i = 0; i < n; ++i) {
        unsigned c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        BYTE e[4];
        int k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (k == 1) e[0] = (BYTE)c;
        else {
            for (int j = k - 1; j > 0; --j, c >>= 6) e[j] = (BYTE)(0x80 | (c & 0x3F));
            e[0] = (BYTE)((k == 2 ? 0xC0 : k == 3 ? 0xE0 : 0xF0) | c);
        }
        if (size) {
            if (count + k > size) {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return 0;
            }
            memcpy(out + count, e, k);
        }
        count += k;
    }
    return count;
}

// EnumSystemLocalesW's callback, for the ANSI enumeration.
inline LOCALE_ENUMPROCW localeCallback;
inline BOOL CALLBACK localeA(LPSTR name) {
    Wide w(name);
    return localeCallback(w);
}

inline DWORD volatile startupLoaded;
inline WCHAR startupDesktop[MAX_PATH], startupTitle[MAX_PATH];

}

// Not W functions, so the generic lookup does not apply: the real ones unless UTF-8 is asked for on the ANSI path.
extern "C" int WINAPI ccc9x_MultiByteToWideChar(UINT cp, DWORD flags, LPCCH s, int n, LPWSTR out, int size) {
    if (cp == CP_UTF8 && thunks9x::ansi()) return thunks9x::utf8ToWide(flags, s, n, out, size);
    static void* volatile fn;
    typedef int(WINAPI * Fn)(UINT, DWORD, LPCCH, int, LPWSTR, int);
    return reinterpret_cast<Fn>(thunks9x::real(&fn, "kernel32.dll", "MultiByteToWideChar"))(cp, flags, s, n, out, size);
}
__pragma(warning(suppress : 4483)) extern "C" __declspec(selectany) void const* const __identifier("_imp__MultiByteToWideChar@24") =
    reinterpret_cast<void const*>(&ccc9x_MultiByteToWideChar);

extern "C" int WINAPI ccc9x_WideCharToMultiByte(UINT cp, DWORD flags, LPCWCH s, int n, LPSTR out, int size, LPCCH def, LPBOOL used) {
    if (cp == CP_UTF8 && thunks9x::ansi()) return thunks9x::wideToUtf8(s, n, out, size);
    static void* volatile fn;
    typedef int(WINAPI * Fn)(UINT, DWORD, LPCWCH, int, LPSTR, int, LPCCH, LPBOOL);
    return reinterpret_cast<Fn>(thunks9x::real(&fn, "kernel32.dll", "WideCharToMultiByte"))(cp, flags, s, n, out, size, def, used);
}
__pragma(warning(suppress : 4483)) extern "C" __declspec(selectany) void const* const __identifier("_imp__WideCharToMultiByte@32") =
    reinterpret_cast<void const*>(&ccc9x_WideCharToMultiByte);

// kernel32: files and directories

THUNK9X(HANDLE, CreateFileW, 28, (LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD how, DWORD flags, HANDLE model),
        (name, access, share, sa, how, flags, model), { return CreateFileA(thunks9x::Ansi(name), access, share, sa, how, flags, model); })

THUNK9X(BOOL, DeleteFileW, 4, (LPCWSTR name), (name), { return DeleteFileA(thunks9x::Ansi(name)); })
THUNK9X(BOOL, MoveFileW, 8, (LPCWSTR from, LPCWSTR to), (from, to), { return MoveFileA(thunks9x::Ansi(from), thunks9x::Ansi(to)); })
THUNK9X(BOOL, CreateDirectoryW, 8, (LPCWSTR name, LPSECURITY_ATTRIBUTES sa), (name, sa), { return CreateDirectoryA(thunks9x::Ansi(name), sa); })
THUNK9X(BOOL, RemoveDirectoryW, 4, (LPCWSTR name), (name), { return RemoveDirectoryA(thunks9x::Ansi(name)); })
THUNK9X(BOOL, SetCurrentDirectoryW, 4, (LPCWSTR name), (name), { return SetCurrentDirectoryA(thunks9x::Ansi(name)); })
THUNK9X(DWORD, GetFileAttributesW, 4, (LPCWSTR name), (name), { return GetFileAttributesA(thunks9x::Ansi(name)); })
THUNK9X(BOOL, SetFileAttributesW, 8, (LPCWSTR name, DWORD a), (name, a), { return SetFileAttributesA(thunks9x::Ansi(name), a); })

// Progress and the other flags are not used; Windows 9x has no CopyFileEx.
THUNK9X(BOOL, CopyFileExW, 24, (LPCWSTR from, LPCWSTR to, LPPROGRESS_ROUTINE progress, LPVOID data, LPBOOL cancel, DWORD flags),
        (from, to, progress, data, cancel, flags), {
            (void)progress, (void)data, (void)cancel;
            return CopyFileA(thunks9x::Ansi(from), thunks9x::Ansi(to), (flags & COPY_FILE_FAIL_IF_EXISTS) != 0);
        })

// Windows 95 has no GetFileAttributesExA: the attributes, and sizes and times from the directory entry.
THUNK9X(BOOL, GetFileAttributesExW, 12, (LPCWSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info), (name, level, info), {
    (void)level;
    thunks9x::Ansi a(name);
    DWORD attr = GetFileAttributesA(a);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;
    auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
    memset(d, 0, sizeof *d);
    d->dwFileAttributes = attr;
    WIN32_FIND_DATAA f;
    HANDLE h = FindFirstFileA(a, &f);
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        d->ftCreationTime = f.ftCreationTime;
        d->ftLastAccessTime = f.ftLastAccessTime;
        d->ftLastWriteTime = f.ftLastWriteTime;
        d->nFileSizeHigh = f.nFileSizeHigh;
        d->nFileSizeLow = f.nFileSizeLow;
    }
    return TRUE;
})

THUNK9X(HANDLE, FindFirstFileW, 8, (LPCWSTR name, LPWIN32_FIND_DATAW data), (name, data), {
    WIN32_FIND_DATAA a;
    HANDLE h = FindFirstFileA(thunks9x::Ansi(name), &a);
    if (h != INVALID_HANDLE_VALUE) thunks9x::findDataW(a, data);
    return h;
})

THUNK9X(BOOL, FindNextFileW, 8, (HANDLE h, LPWIN32_FIND_DATAW data), (h, data), {
    WIN32_FIND_DATAA a;
    if (!FindNextFileA(h, &a)) return FALSE;
    thunks9x::findDataW(a, data);
    return TRUE;
})

THUNK9X(HANDLE, FindFirstChangeNotificationW, 12, (LPCWSTR name, BOOL tree, DWORD filter), (name, tree, filter),
        { return FindFirstChangeNotificationA(thunks9x::Ansi(name), tree, filter); })

THUNK9X(DWORD, GetFullPathNameW, 16, (LPCWSTR name, DWORD size, LPWSTR buf, LPWSTR* part), (name, size, buf, part), {
    char full[MAX_PATH * 2];
    DWORD n = GetFullPathNameA(thunks9x::Ansi(name), sizeof full, full, nullptr);
    if (!n || n >= sizeof full) return 0;
    DWORD r = thunks9x::putW(full, (int)n, buf, size);
    if (part && buf && r < size) {
        LPWSTR s = buf + r;
        while (s > buf && s[-1] != L'\\' && s[-1] != L'/') --s;
        *part = *s ? s : nullptr;
    }
    return r;
})

THUNK9X(DWORD, GetShortPathNameW, 12, (LPCWSTR name, LPWSTR buf, DWORD size), (name, buf, size), {
    char a[MAX_PATH * 2];
    DWORD n = GetShortPathNameA(thunks9x::Ansi(name), a, sizeof a);
    return n && n < sizeof a ? thunks9x::putW(a, (int)n, buf, size) : 0;
})

THUNK9X(DWORD, GetCurrentDirectoryW, 8, (DWORD size, LPWSTR buf), (size, buf), {
    char a[MAX_PATH * 2];
    DWORD n = GetCurrentDirectoryA(sizeof a, a);
    return n && n < sizeof a ? thunks9x::putW(a, (int)n, buf, size) : 0;
})

THUNK9X(UINT, GetSystemDirectoryW, 8, (LPWSTR buf, UINT size), (buf, size), {
    char a[MAX_PATH * 2];
    UINT n = GetSystemDirectoryA(a, sizeof a);
    return n && n < sizeof a ? thunks9x::putW(a, (int)n, buf, size) : 0;
})

THUNK9X(BOOL, GetVolumeInformationW, 32, (LPCWSTR root, LPWSTR name, DWORD nameSize, LPDWORD serial, LPDWORD maxLength, LPDWORD flags, LPWSTR fs, DWORD fsSize),
        (root, name, nameSize, serial, maxLength, flags, fs, fsSize), {
            char n[MAX_PATH * 2] = {}, f[MAX_PATH] = {};
            if (!GetVolumeInformationA(thunks9x::Ansi(root), n, sizeof n, serial, maxLength, flags, f, sizeof f)) return FALSE;
            thunks9x::copyW(n, -1, name, (int)nameSize);
            thunks9x::copyW(f, -1, fs, (int)fsSize);
            return TRUE;
        })

// GetDiskFreeSpaceExA is Windows 95 OSR2 and later; before, GetDiskFreeSpaceA on the drive's root.
THUNK9X(BOOL, GetDiskFreeSpaceExW, 16, (LPCWSTR dir, PULARGE_INTEGER avail, PULARGE_INTEGER total, PULARGE_INTEGER free),
        (dir, avail, total, free), {
            thunks9x::Ansi a(dir);
            typedef BOOL(WINAPI * Ex)(LPCSTR, PULARGE_INTEGER, PULARGE_INTEGER, PULARGE_INTEGER);
            static void* volatile ex;
            if (Ex f = reinterpret_cast<Ex>(thunks9x::real(&ex, "kernel32.dll", "GetDiskFreeSpaceExA"))) return f(a, avail, total, free);
            char root[MAX_PATH * 2] = {};
            const char* p = a;
            if (p && p[0] && p[1] == ':') root[0] = p[0], root[1] = ':', root[2] = '\\';
            else if (p && p[0] == '\\' && p[1] == '\\') {
                // \\server\share\ : up to the fourth backslash.
                int slashes = 0, i = 0;
                for (; p[i] && i < (int)sizeof root - 2; ++i) {
                    if ((p[i] == '\\' || p[i] == '/') && ++slashes == 4) break;
                    root[i] = p[i];
                }
                root[i] = '\\';
            }
            DWORD perCluster, bytes, freeClusters, clusters;
            if (!GetDiskFreeSpaceA(root[0] ? root : nullptr, &perCluster, &bytes, &freeClusters, &clusters)) return FALSE;
            ULONGLONG unit = (ULONGLONG)perCluster * bytes;
            if (avail) avail->QuadPart = unit * freeClusters;
            if (free) free->QuadPart = unit * freeClusters;
            if (total) total->QuadPart = unit * clusters;
            return TRUE;
        })

THUNK9X(HANDLE, CreateFileMappingW, 24, (HANDLE h, LPSECURITY_ATTRIBUTES sa, DWORD protect, DWORD high, DWORD low, LPCWSTR name),
        (h, sa, protect, high, low, name), { return CreateFileMappingA(h, sa, protect, high, low, thunks9x::Ansi(name)); })
THUNK9X(HANDLE, OpenFileMappingW, 12, (DWORD access, BOOL inherit, LPCWSTR name), (access, inherit, name),
        { return OpenFileMappingA(access, inherit, thunks9x::Ansi(name)); })
THUNK9X(HANDLE, CreateEventW, 16, (LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name), (sa, manual, initial, name),
        { return CreateEventA(sa, manual, initial, thunks9x::Ansi(name)); })

// Windows 9x has no named pipe servers (its CreateNamedPipeA fails): ccc then makes an anonymous pipe.
THUNK9X(HANDLE, CreateNamedPipeW, 32, (LPCWSTR name, DWORD open, DWORD mode, DWORD instances, DWORD out, DWORD in, DWORD timeout, LPSECURITY_ATTRIBUTES sa),
        (name, open, mode, instances, out, in, timeout, sa), {
            typedef HANDLE(WINAPI * Fn)(LPCSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPSECURITY_ATTRIBUTES);
            static void* volatile fn;
            if (Fn f = reinterpret_cast<Fn>(thunks9x::real(&fn, "kernel32.dll", "CreateNamedPipeA")))
                return f(thunks9x::Ansi(name), open, mode, instances, out, in, timeout, sa);
            SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
            return INVALID_HANDLE_VALUE;
        })

// kernel32: modules, processes, environment

THUNK9X(HMODULE, GetModuleHandleW, 4, (LPCWSTR name), (name), { return GetModuleHandleA(thunks9x::Ansi(name)); })
THUNK9X(HMODULE, LoadLibraryW, 4, (LPCWSTR name), (name), { return LoadLibraryA(thunks9x::Ansi(name)); })
THUNK9X(HMODULE, LoadLibraryExW, 12, (LPCWSTR name, HANDLE file, DWORD flags), (name, file, flags),
        { return LoadLibraryExA(thunks9x::Ansi(name), file, flags); })

THUNK9X(DWORD, GetModuleFileNameW, 12, (HMODULE h, LPWSTR buf, DWORD size), (h, buf, size), {
    char a[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(h, a, sizeof a);
    return n ? (DWORD)thunks9x::copyW(a, (int)n, buf, (int)size) : 0;
})

// The C runtime reads it once at startup; the strings stay.
THUNK9X(void, GetStartupInfoW, 4, (LPSTARTUPINFOW si), (si), {
    STARTUPINFOA a = { sizeof(a) };
    GetStartupInfoA(&a);
    if (!thunks9x::startupLoaded) {
        thunks9x::copyW(a.lpDesktop, -1, thunks9x::startupDesktop, MAX_PATH);
        thunks9x::copyW(a.lpTitle, -1, thunks9x::startupTitle, MAX_PATH);
        thunks9x::startupLoaded = 1;
    }
    memcpy(si, &a, sizeof a);
    si->lpReserved = nullptr;
    si->lpDesktop = a.lpDesktop ? thunks9x::startupDesktop : nullptr;
    si->lpTitle = a.lpTitle ? thunks9x::startupTitle : nullptr;
})

// The startup info and a Unicode environment block (double-null-terminated) in ANSI.
THUNK9X(BOOL, CreateProcessW, 40,
        (LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env, LPCWSTR dir, LPSTARTUPINFOW si,
         LPPROCESS_INFORMATION pi),
        (app, cmd, pa, ta, inherit, flags, env, dir, si, pi), {
            thunks9x::Ansi a(app), c(cmd), d(dir), desktop(si->lpDesktop), title(si->lpTitle);
            STARTUPINFOEXA s = {};
            memcpy(&s, si, si->cb < sizeof s ? si->cb : sizeof s);
            s.StartupInfo.lpReserved = nullptr;
            s.StartupInfo.lpDesktop = desktop;
            s.StartupInfo.lpTitle = title;
            const WCHAR* e = static_cast<const WCHAR*>(env);
            int n = 0;
            if (e && (flags & CREATE_UNICODE_ENVIRONMENT))
                while (e[n] || e[n + 1]) ++n;
            thunks9x::Ansi block(e && (flags & CREATE_UNICODE_ENVIRONMENT) ? e : nullptr, n + 2);
            if (block) flags &= ~CREATE_UNICODE_ENVIRONMENT;
            return CreateProcessA(a, c, pa, ta, inherit, flags, block ? static_cast<LPVOID>(block) : env, d, &s.StartupInfo, pi);
        })

THUNK9X(LPWCH, GetEnvironmentStringsW, 0, (), (), {
    LPCH a = GetEnvironmentStrings();
    if (!a) return nullptr;
    int n = 0;
    while (a[n] || a[n + 1]) ++n;
    n += 2;
    int w = MultiByteToWideChar(CP_ACP, 0, a, n, nullptr, 0);
    LPWCH out = static_cast<LPWCH>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (w + 2) * sizeof(WCHAR)));
    if (out) MultiByteToWideChar(CP_ACP, 0, a, n, out, w);
    FreeEnvironmentStringsA(a);
    return out;
})

THUNK9X(BOOL, FreeEnvironmentStringsW, 4, (LPWCH block), (block), { return block && HeapFree(GetProcessHeap(), 0, block); })

THUNK9X(DWORD, GetEnvironmentVariableW, 12, (LPCWSTR name, LPWSTR buf, DWORD size), (name, buf, size), {
    thunks9x::Buffer<char> a(32768);
    if (!a.p) return 0;
    DWORD n = GetEnvironmentVariableA(thunks9x::Ansi(name), a.p, 32768);
    return n && n < 32768 ? thunks9x::putW(a.p, (int)n, buf, size) : 0;
})

THUNK9X(BOOL, SetEnvironmentVariableW, 8, (LPCWSTR name, LPCWSTR value), (name, value),
        { return SetEnvironmentVariableA(thunks9x::Ansi(name), thunks9x::Ansi(value)); })

// The size needed includes the null.
THUNK9X(DWORD, ExpandEnvironmentStringsW, 12, (LPCWSTR src, LPWSTR dst, DWORD size), (src, dst, size), {
    thunks9x::Buffer<char> a(32768);
    if (!a.p) return 0;
    DWORD n = ExpandEnvironmentStringsA(thunks9x::Ansi(src), a.p, 32768);
    if (!n || n > 32768) return 0;
    int w = MultiByteToWideChar(CP_ACP, 0, a.p, (int)n, nullptr, 0);
    if (dst && (DWORD)w <= size) MultiByteToWideChar(CP_ACP, 0, a.p, (int)n, dst, w);
    return (DWORD)w;
})

// With insertions the arguments would have to be converted too; ccc and the C runtime use none.
THUNK9X(DWORD, FormatMessageW, 28, (DWORD flags, LPCVOID src, DWORD id, DWORD lang, LPWSTR buf, DWORD size, va_list* args),
        (flags, src, id, lang, buf, size, args), {
            thunks9x::Ansi from(flags & FORMAT_MESSAGE_FROM_STRING ? static_cast<LPCWSTR>(src) : nullptr);
            LPSTR a = nullptr;
            DWORD n = FormatMessageA(flags | FORMAT_MESSAGE_ALLOCATE_BUFFER, flags & FORMAT_MESSAGE_FROM_STRING ? static_cast<LPCVOID>(from) : src, id, lang,
                                     reinterpret_cast<LPSTR>(&a), 0, args);
            if (!n || !a) return 0;
            DWORD r = 0;
            if (flags & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
                thunks9x::Wide w(a, (int)n);
                if (LPWSTR out = static_cast<LPWSTR>(LocalAlloc(LMEM_FIXED, (w.len + 1) * sizeof(WCHAR)))) {
                    memcpy(out, (LPWSTR)w, (w.len + 1) * sizeof(WCHAR));
                    *reinterpret_cast<LPWSTR*>(buf) = out;
                    r = (DWORD)w.len;
                }
            }
            else {
                r = thunks9x::putW(a, (int)n, buf, size);
                if (r >= size) r = 0, SetLastError(ERROR_INSUFFICIENT_BUFFER);
            }
            LocalFree(a);
            return r;
        })

// kernel32: the console, in its code pages

THUNK9X(BOOL, SetConsoleTitleW, 4, (LPCWSTR t), (t), { return SetConsoleTitleA(thunks9x::Ansi(t, -1, GetConsoleOutputCP())); })

THUNK9X(DWORD, GetConsoleTitleW, 8, (LPWSTR buf, DWORD size), (buf, size), {
    char a[1024];
    DWORD n = GetConsoleTitleA(a, sizeof a);
    return n ? (DWORD)thunks9x::copyW(a, (int)n, buf, (int)size, GetConsoleOutputCP()) : 0;
})

THUNK9X(BOOL, WriteConsoleW, 20, (HANDLE h, const VOID* text, DWORD n, LPDWORD written, LPVOID reserved), (h, text, n, written, reserved), {
    thunks9x::Ansi a(static_cast<LPCWSTR>(text), (int)n, GetConsoleOutputCP());
    DWORD done = 0;
    BOOL ok = WriteConsoleA(h, a, (DWORD)a.len, &done, reserved);
    if (written) *written = ok ? n : 0;
    return ok;
})

THUNK9X(BOOL, ReadConsoleW, 20, (HANDLE h, LPVOID buf, DWORD n, LPDWORD read, PCONSOLE_READCONSOLE_CONTROL control), (h, buf, n, read, control), {
    (void)control;
    thunks9x::Buffer<char> a(n + 1);
    DWORD got = 0;
    if (!a.p || !ReadConsoleA(h, a.p, n, &got, nullptr)) return FALSE;
    int w = got ? MultiByteToWideChar(GetConsoleCP(), 0, a.p, (int)got, static_cast<LPWSTR>(buf), (int)n) : 0;
    if (read) *read = (DWORD)w;
    return TRUE;
})

namespace thunks9x {
inline void keysW(PINPUT_RECORD r, DWORD n) {
    UINT cp = GetConsoleCP();
    for (DWORD i = 0; i < n; ++i)
        if (r[i].EventType == KEY_EVENT) {
            char c = r[i].Event.KeyEvent.uChar.AsciiChar;
            r[i].Event.KeyEvent.uChar.UnicodeChar = c ? charW(&c, 1, cp) : 0;
        }
}
}

THUNK9X(BOOL, PeekConsoleInputW, 16, (HANDLE h, PINPUT_RECORD r, DWORD n, LPDWORD got), (h, r, n, got), {
    if (!PeekConsoleInputA(h, r, n, got)) return FALSE;
    thunks9x::keysW(r, *got);
    return TRUE;
})

THUNK9X(BOOL, ReadConsoleInputW, 16, (HANDLE h, PINPUT_RECORD r, DWORD n, LPDWORD got), (h, r, n, got), {
    if (!ReadConsoleInputA(h, r, n, got)) return FALSE;
    thunks9x::keysW(r, *got);
    return TRUE;
})

THUNK9X(BOOL, FillConsoleOutputCharacterW, 20, (HANDLE h, WCHAR c, DWORD n, COORD at, LPDWORD done), (h, c, n, at, done), {
    char a[2];
    thunks9x::charA(c, a, GetConsoleOutputCP());
    return FillConsoleOutputCharacterA(h, a[0], n, at, done);
})

// kernel32: locale (the C runtime's, and ccc's dates and upper case)

THUNK9X(int, GetLocaleInfoW, 16, (LCID id, LCTYPE type, LPWSTR buf, int size), (id, type, buf, size), {
    char a[256];
    // A number as a DWORD (Windows NT 4 and 98 and later): parsed from the text.
    if (type & LOCALE_RETURN_NUMBER) {
        if (!GetLocaleInfoA(thunks9x::lcidA(id), type & ~LOCALE_RETURN_NUMBER, a, sizeof a)) return 0;
        if (!size) return 2;
        if (size < 2) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        DWORD v = 0;
        for (const char* p = a; *p >= '0' && *p <= '9'; ++p) v = v * 10 + (DWORD)(*p - '0');
        memcpy(buf, &v, sizeof v);
        return 2;
    }
    int n = GetLocaleInfoA(thunks9x::lcidA(id), type, a, sizeof a);
    return n ? MultiByteToWideChar(CP_ACP, 0, a, n, buf, size) : 0;
})

THUNK9X(int, GetDateFormatW, 24, (LCID id, DWORD flags, const SYSTEMTIME* t, LPCWSTR format, LPWSTR buf, int size), (id, flags, t, format, buf, size), {
    char a[256];
    int n = GetDateFormatA(thunks9x::lcidA(id), flags, t, thunks9x::Ansi(format), a, sizeof a);
    return n ? MultiByteToWideChar(CP_ACP, 0, a, n, buf, size) : 0;
})

THUNK9X(int, GetTimeFormatW, 24, (LCID id, DWORD flags, const SYSTEMTIME* t, LPCWSTR format, LPWSTR buf, int size), (id, flags, t, format, buf, size), {
    char a[256];
    int n = GetTimeFormatA(thunks9x::lcidA(id), flags, t, thunks9x::Ansi(format), a, sizeof a);
    return n ? MultiByteToWideChar(CP_ACP, 0, a, n, buf, size) : 0;
})

// A sort key is bytes, the same from either; other mappings come back as text.
THUNK9X(int, LCMapStringW, 24, (LCID id, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int size), (id, flags, src, n, dst, size), {
    thunks9x::Ansi a(src, n);
    int an = a.len + (n < 0 ? 1 : 0);
    if (flags & LCMAP_SORTKEY) return LCMapStringA(thunks9x::lcidA(id), flags, a, an, reinterpret_cast<LPSTR>(dst), size);
    int cap = an * 2 + 16;
    thunks9x::Buffer<char> b(cap);
    int m = b.p ? LCMapStringA(thunks9x::lcidA(id), flags, a, an, b.p, cap) : 0;
    return m ? MultiByteToWideChar(CP_ACP, 0, b.p, m, dst, size) : 0;
})

THUNK9X(int, CompareStringW, 24, (LCID id, DWORD flags, LPCWSTR s1, int n1, LPCWSTR s2, int n2), (id, flags, s1, n1, s2, n2), {
    thunks9x::Ansi a(s1, n1), b(s2, n2);
    return CompareStringA(thunks9x::lcidA(id), flags, a, a.len, b, b.len);
})

THUNK9X(int, lstrcmpiW, 8, (LPCWSTR s1, LPCWSTR s2), (s1, s2), { return lstrcmpiA(thunks9x::Ansi(s1), thunks9x::Ansi(s2)); })

// Character by character: a character with no ANSI form has no type.
THUNK9X(BOOL, GetStringTypeW, 16, (DWORD type, LPCWSTR src, int n, LPWORD out), (type, src, n, out), {
    if (n < 0) n = (int)wcslen(src) + 1;
    for (int i = 0; i < n; ++i) {
        char a[2];
        BOOL lost = FALSE;
        WORD t[2] = {};
        int k = WideCharToMultiByte(CP_ACP, 0, src + i, 1, a, 2, nullptr, &lost);
        if (k > 0 && !lost) GetStringTypeA(LOCALE_USER_DEFAULT, type, a, k, t);
        out[i] = t[0];
    }
    return TRUE;
})

THUNK9X(BOOL, EnumSystemLocalesW, 8, (LOCALE_ENUMPROCW callback, DWORD flags), (callback, flags), {
    thunks9x::localeCallback = callback;
    return EnumSystemLocalesA(thunks9x::localeA, flags);
})

// advapi32: the registry. Text values are converted; others pass as they are.

#define THUNK9X_ADVAPI(ret, name, size, params, args, ...) THUNK9X_IN("advapi32.dll", ret, name, size, params, args, __VA_ARGS__)

THUNK9X_ADVAPI(LSTATUS, RegOpenKeyExW, 20, (HKEY key, LPCWSTR sub, DWORD options, REGSAM sam, PHKEY out), (key, sub, options, sam, out),
               { return RegOpenKeyExA(key, thunks9x::Ansi(sub), options, sam, out); })

THUNK9X_ADVAPI(LSTATUS, RegCreateKeyExW, 36,
               (HKEY key, LPCWSTR sub, DWORD reserved, LPWSTR cls, DWORD options, REGSAM sam, LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disposition),
               (key, sub, reserved, cls, options, sam, sa, out, disposition),
               { return RegCreateKeyExA(key, thunks9x::Ansi(sub), reserved, thunks9x::Ansi(cls), options, sam, sa, out, disposition); })

THUNK9X_ADVAPI(LSTATUS, RegDeleteKeyW, 8, (HKEY key, LPCWSTR sub), (key, sub), { return RegDeleteKeyA(key, thunks9x::Ansi(sub)); })
THUNK9X_ADVAPI(LSTATUS, RegDeleteValueW, 8, (HKEY key, LPCWSTR name), (key, name), { return RegDeleteValueA(key, thunks9x::Ansi(name)); })

THUNK9X_ADVAPI(LSTATUS, RegEnumKeyExW, 32, (HKEY key, DWORD i, LPWSTR name, LPDWORD n, LPDWORD reserved, LPWSTR cls, LPDWORD clsN, PFILETIME written),
               (key, i, name, n, reserved, cls, clsN, written), {
                   char a[MAX_PATH * 2], c[MAX_PATH * 2];
                   DWORD an = sizeof a, cn = sizeof c;
                   LSTATUS r = RegEnumKeyExA(key, i, a, &an, reserved, cls ? c : nullptr, cls ? &cn : nullptr, written);
                   if (r != ERROR_SUCCESS) return r;
                   thunks9x::Wide w(a, (int)an), wc(cls ? c : nullptr, (int)cn);
                   if ((DWORD)w.len >= *n || (cls && clsN && (DWORD)wc.len >= *clsN)) return ERROR_MORE_DATA;
                   memcpy(name, (LPWSTR)w, (w.len + 1) * sizeof(WCHAR));
                   *n = (DWORD)w.len;
                   if (cls && clsN) {
                       memcpy(cls, (LPWSTR)wc, (wc.len + 1) * sizeof(WCHAR));
                       *clsN = (DWORD)wc.len;
                   }
                   return ERROR_SUCCESS;
               })

namespace thunks9x {
inline bool textValue(DWORD type) { return type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ; }
}

THUNK9X_ADVAPI(LSTATUS, RegQueryValueExW, 24, (HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size),
               (key, name, reserved, type, data, size), {
                   thunks9x::Ansi n(name);
                   DWORD t = 0, an = 0;
                   LSTATUS r = RegQueryValueExA(key, n, reserved, &t, nullptr, &an);
                   if (r != ERROR_SUCCESS) return r;
                   thunks9x::Buffer<BYTE> b(an + 2);
                   if (!b.p) return ERROR_NOT_ENOUGH_MEMORY;
                   r = RegQueryValueExA(key, n, reserved, &t, b.p, &an);
                   if (r != ERROR_SUCCESS) return r;
                   if (type) *type = t;
                   bool text = thunks9x::textValue(t);
                   DWORD need = text ? (an ? (DWORD)MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<LPCSTR>(b.p), (int)an, nullptr, 0) * 2 : 0) : an;
                   if (!data) {
                       if (size) *size = need;
                       return ERROR_SUCCESS;
                   }
                   if (!size) return ERROR_INVALID_PARAMETER;
                   if (need > *size) {
                       *size = need;
                       return ERROR_MORE_DATA;
                   }
                   if (text) {
                       if (an) MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<LPCSTR>(b.p), (int)an, reinterpret_cast<LPWSTR>(data), (int)need / 2);
                   }
                   else memcpy(data, b.p, an);
                   *size = need;
                   return ERROR_SUCCESS;
               })

THUNK9X_ADVAPI(LSTATUS, RegSetValueExW, 24, (HKEY key, LPCWSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD size),
               (key, name, reserved, type, data, size), {
                   thunks9x::Ansi n(name);
                   if (!thunks9x::textValue(type) || !data) return RegSetValueExA(key, n, reserved, type, data, size);
                   thunks9x::Ansi v(reinterpret_cast<LPCWSTR>(data), (int)(size / 2));
                   return RegSetValueExA(key, n, reserved, type, reinterpret_cast<const BYTE*>(static_cast<LPSTR>(v)), (DWORD)v.len);
               })

// gdi32: the fonts of the GDI glyph renderer. TextOutW and GetTextExtentPoint32W are Windows 95's own.

#define THUNK9X_GDI(ret, name, size, params, args, ...) THUNK9X_IN("gdi32.dll", ret, name, size, params, args, __VA_ARGS__)

THUNK9X_GDI(HFONT, CreateFontW, 56,
            (int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline, DWORD strike, DWORD charset, DWORD precision, DWORD clip,
             DWORD quality, DWORD pitch, LPCWSTR face),
            (h, w, esc, orient, weight, italic, underline, strike, charset, precision, clip, quality, pitch, face),
            { return CreateFontA(h, w, esc, orient, weight, italic, underline, strike, charset, precision, clip, quality, pitch, thunks9x::Ansi(face)); })

THUNK9X_GDI(int, GetTextFaceW, 12, (HDC dc, int size, LPWSTR buf), (dc, size, buf), {
    char a[LF_FACESIZE * 2];
    if (!GetTextFaceA(dc, sizeof a, a)) return 0;
    if (!buf) return MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0);
    return thunks9x::copyW(a, -1, buf, size) + 1;
})

namespace thunks9x {
inline void textMetricsW(const TEXTMETRICA& a, TEXTMETRICW* w) {
    memcpy(w, &a, offsetof(TEXTMETRICA, tmFirstChar));
    w->tmFirstChar = charW(reinterpret_cast<const char*>(&a.tmFirstChar), 1);
    w->tmLastChar = charW(reinterpret_cast<const char*>(&a.tmLastChar), 1);
    w->tmDefaultChar = charW(reinterpret_cast<const char*>(&a.tmDefaultChar), 1);
    w->tmBreakChar = charW(reinterpret_cast<const char*>(&a.tmBreakChar), 1);
    w->tmItalic = a.tmItalic;
    w->tmUnderlined = a.tmUnderlined;
    w->tmStruckOut = a.tmStruckOut;
    w->tmPitchAndFamily = a.tmPitchAndFamily;
    w->tmCharSet = a.tmCharSet;
}
}

THUNK9X_GDI(BOOL, GetTextMetricsW, 8, (HDC dc, LPTEXTMETRICW tm), (dc, tm), {
    TEXTMETRICA a;
    if (!GetTextMetricsA(dc, &a)) return FALSE;
    thunks9x::textMetricsW(a, tm);
    return TRUE;
})

// The metrics only: the face and family names (at the end) are not converted, their offsets are 0.
static_assert(offsetof(OUTLINETEXTMETRICA, otmpFamilyName) - offsetof(OUTLINETEXTMETRICA, otmFiller) ==
                  offsetof(OUTLINETEXTMETRICW, otmpFamilyName) - offsetof(OUTLINETEXTMETRICW, otmFiller),
              "the outline metrics after the text metrics differ");
THUNK9X_GDI(UINT, GetOutlineTextMetricsW, 12, (HDC dc, UINT size, LPOUTLINETEXTMETRICW otm), (dc, size, otm), {
    if (!otm) return GetOutlineTextMetricsA(dc, 0, nullptr) ? (UINT)sizeof(OUTLINETEXTMETRICW) : 0;
    if (size < sizeof(OUTLINETEXTMETRICW)) return 0;
    UINT need = GetOutlineTextMetricsA(dc, 0, nullptr);
    thunks9x::Buffer<BYTE> b(need);
    auto* a = reinterpret_cast<OUTLINETEXTMETRICA*>(b.p);
    if (!need || !b.p || !GetOutlineTextMetricsA(dc, need, a)) return 0;
    memset(otm, 0, sizeof *otm);
    otm->otmSize = sizeof *otm;
    thunks9x::textMetricsW(a->otmTextMetrics, &otm->otmTextMetrics);
    memcpy(&otm->otmFiller, &a->otmFiller, offsetof(OUTLINETEXTMETRICA, otmpFamilyName) - offsetof(OUTLINETEXTMETRICA, otmFiller));
    return sizeof *otm;
})

// shell32 and mpr

#define THUNK9X_SHELL(ret, name, size, params, args, ...) THUNK9X_IN("shell32.dll", ret, name, size, params, args, __VA_ARGS__)

THUNK9X_SHELL(HINSTANCE, ShellExecuteW, 24, (HWND hwnd, LPCWSTR op, LPCWSTR file, LPCWSTR params, LPCWSTR dir, INT show),
              (hwnd, op, file, params, dir, show),
              { return ShellExecuteA(hwnd, thunks9x::Ansi(op), thunks9x::Ansi(file), thunks9x::Ansi(params), thunks9x::Ansi(dir), show); })

THUNK9X_SHELL(BOOL, ShellExecuteExW, 4, (SHELLEXECUTEINFOW* w), (w), {
    thunks9x::Ansi verb(w->lpVerb), file(w->lpFile), params(w->lpParameters), dir(w->lpDirectory),
        cls(w->fMask & SEE_MASK_CLASSNAME ? w->lpClass : nullptr);
    SHELLEXECUTEINFOA a;
    memcpy(&a, w, sizeof a);
    a.cbSize = sizeof a;
    a.lpVerb = verb;
    a.lpFile = file;
    a.lpParameters = params;
    a.lpDirectory = dir;
    if (w->fMask & SEE_MASK_CLASSNAME) a.lpClass = cls;
    BOOL ok = ShellExecuteExA(&a);
    w->hInstApp = a.hInstApp;
    w->hProcess = a.hProcess;
    return ok;
})

THUNK9X_SHELL(DWORD_PTR, SHGetFileInfoW, 20, (LPCWSTR path, DWORD attr, SHFILEINFOW* info, UINT size, UINT flags), (path, attr, info, size, flags), {
    (void)size;
    thunks9x::Ansi a(path);
    if (!info) return SHGetFileInfoA(a, attr, nullptr, 0, flags);
    SHFILEINFOA s = {};
    DWORD_PTR r = SHGetFileInfoA(a, attr, &s, sizeof s, flags);
    info->hIcon = s.hIcon;
    info->iIcon = s.iIcon;
    info->dwAttributes = s.dwAttributes;
    thunks9x::copyW(s.szDisplayName, -1, info->szDisplayName, MAX_PATH);
    thunks9x::copyW(s.szTypeName, -1, info->szTypeName, 80);
    return r;
})

THUNK9X_SHELL(UINT, DragQueryFileW, 16, (HDROP drop, UINT i, LPWSTR buf, UINT size), (drop, i, buf, size), {
    if (i == 0xFFFFFFFF) return DragQueryFileA(drop, i, nullptr, 0);
    UINT n = DragQueryFileA(drop, i, nullptr, 0);
    thunks9x::Buffer<char> a(n + 1);
    if (!n || !a.p || !DragQueryFileA(drop, i, a.p, n + 1)) return 0;
    if (!buf) return (UINT)thunks9x::Wide(a.p, (int)n).len;
    return (UINT)thunks9x::copyW(a.p, (int)n, buf, (int)size);
})

// Shell 4.0 (Windows 95) takes the first version of the structure, without balloons; later shells the second.
THUNK9X_SHELL(BOOL, Shell_NotifyIconW, 8, (DWORD message, PNOTIFYICONDATAW w), (message, w), {
    NOTIFYICONDATAA a = {};
    a.hWnd = w->hWnd;
    a.uID = w->uID;
    a.uFlags = w->uFlags;
    a.uCallbackMessage = w->uCallbackMessage;
    a.hIcon = w->hIcon;
    WideCharToMultiByte(CP_ACP, 0, w->szTip, -1, a.szTip, sizeof a.szTip - 1, nullptr, nullptr);
    if (w->uFlags & NIF_INFO) {
        WideCharToMultiByte(CP_ACP, 0, w->szInfo, -1, a.szInfo, sizeof a.szInfo - 1, nullptr, nullptr);
        WideCharToMultiByte(CP_ACP, 0, w->szInfoTitle, -1, a.szInfoTitle, sizeof a.szInfoTitle - 1, nullptr, nullptr);
        a.uTimeout = w->uTimeout;
        a.dwInfoFlags = w->dwInfoFlags;
    }
    a.cbSize = FIELD_OFFSET(NOTIFYICONDATAA, guidItem);
    if (Shell_NotifyIconA(message, &a)) return TRUE;
    a.cbSize = FIELD_OFFSET(NOTIFYICONDATAA, szTip[64]);
    a.uFlags &= ~NIF_INFO;
    a.szTip[63] = 0;
    return Shell_NotifyIconA(message, &a);
})

// winnetwk.h declares these without dllimport, so ccc calls them by their own names: those are defined here, and
// mpr.dll is looked up when they are first called.
namespace thunks9x {
template <class F> F mpr(void* volatile* slot, const char* name) { return reinterpret_cast<F>(real(slot, "mpr.dll", name)); }
}

extern "C" DWORD APIENTRY WNetAddConnection2W(LPNETRESOURCEW r, LPCWSTR password, LPCWSTR user, DWORD flags) {
    static void* volatile wide;
    static void* volatile ansi;
    if (auto f = thunks9x::mpr<DWORD(APIENTRY*)(LPNETRESOURCEW, LPCWSTR, LPCWSTR, DWORD)>(&wide, "WNetAddConnection2W")) return f(r, password, user, flags);
    auto f = thunks9x::mpr<DWORD(APIENTRY*)(LPNETRESOURCEA, LPCSTR, LPCSTR, DWORD)>(&ansi, "WNetAddConnection2A");
    if (!f) return ERROR_NOT_SUPPORTED;
    thunks9x::Ansi local(r->lpLocalName), remote(r->lpRemoteName), comment(r->lpComment), provider(r->lpProvider);
    NETRESOURCEA a = { r->dwScope, r->dwType, r->dwDisplayType, r->dwUsage, local, remote, comment, provider };
    return f(&a, thunks9x::Ansi(password), thunks9x::Ansi(user), flags);
}

extern "C" DWORD APIENTRY WNetCancelConnection2W(LPCWSTR name, DWORD flags, BOOL force) {
    static void* volatile wide;
    static void* volatile ansi;
    if (auto f = thunks9x::mpr<DWORD(APIENTRY*)(LPCWSTR, DWORD, BOOL)>(&wide, "WNetCancelConnection2W")) return f(name, flags, force);
    auto f = thunks9x::mpr<DWORD(APIENTRY*)(LPCSTR, DWORD, BOOL)>(&ansi, "WNetCancelConnection2A");
    return f ? f(thunks9x::Ansi(name), flags, force) : ERROR_NOT_SUPPORTED;
}

// --- 3. The window on 9x ---
//
// A window class is registered as ANSI, with a wrapper procedure in place of ccc's W procedure. The wrapper turns
// the ANSI messages that carry text into Unicode and calls the W procedure; DefWindowProcW turns them back for
// DefWindowProcA. GetMessageW and PeekMessageW hand out typed characters as UTF-16 (a DBCS character's two
// WM_CHAR messages as one), and DispatchMessageW gives those to the W procedure directly. Messages that carry
// no text (ccc's own, WM_COPYDATA for the tab handover) pass as they are.

namespace thunks9x {

// The W procedures of the registered classes, one wrapper each.
inline WNDPROC volatile wideProcs[4];
inline LRESULT fromAnsi(WNDPROC w, HWND h, UINT m, WPARAM wp, LPARAM lp);
template <int I> LRESULT CALLBACK ansiProc(HWND h, UINT m, WPARAM wp, LPARAM lp) { return fromAnsi(wideProcs[I], h, m, wp, lp); }
inline const WNDPROC ansiProcs[4] = { ansiProc<0>, ansiProc<1>, ansiProc<2>, ansiProc<3> };

inline WNDPROC ansiProcFor(WNDPROC w) {
    for (int i = 0; i < 4; ++i) {
        void* p = _InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&wideProcs[i]), reinterpret_cast<void*>(w), nullptr);
        if (!p || p == reinterpret_cast<void*>(w)) return ansiProcs[i];
    }
    return nullptr;
}

// The W procedure of one of ccc's windows, or null for any other window.
inline WNDPROC wideProcOf(HWND h) {
    WNDPROC p = reinterpret_cast<WNDPROC>(GetWindowLongA(h, GWL_WNDPROC));
    for (int i = 0; i < 4; ++i)
        if (p == ansiProcs[i]) return wideProcs[i];
    return nullptr;
}

inline bool charMessage(UINT m) { return m == WM_CHAR || m == WM_SYSCHAR || m == WM_DEADCHAR || m == WM_SYSDEADCHAR; }

// WM_IME_CHAR carries a DBCS character with its lead byte in the high byte.
inline WCHAR imeW(WPARAM wp) {
    char s[2] = { (char)(wp >> 8), (char)wp };
    return s[0] ? charW(s, 2) : charW(s + 1, 1);
}
inline WPARAM imeA(WCHAR c) {
    char s[2];
    return charA(c, s) == 2 ? (WPARAM)((BYTE)s[0] << 8 | (BYTE)s[1]) : (WPARAM)(BYTE)s[0];
}

// A message from GetMessageA or PeekMessageA, made Unicode. A DBCS lead byte takes its trail byte, the next
// character message, along when the message was removed.
inline void messageW(MSG* m, bool removed) {
    if (m->message == WM_IME_CHAR) m->wParam = imeW(m->wParam);
    if (!charMessage(m->message)) return;
    char s[2] = { (char)m->wParam, 0 };
    int n = 1;
    MSG trail;
    if (removed && IsDBCSLeadByte((BYTE)s[0]) && PeekMessageA(&trail, m->hwnd, m->message, m->message, PM_REMOVE)) s[1] = (char)trail.wParam, n = 2;
    m->wParam = charW(s, n);
}

inline LRESULT fromAnsi(WNDPROC w, HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_NCCREATE:
    case WM_CREATE: {
        const CREATESTRUCTA* a = reinterpret_cast<const CREATESTRUCTA*>(lp);
        bool atom = IS_INTRESOURCE(a->lpszClass);
        Wide name(a->lpszName), cls(atom ? nullptr : a->lpszClass);
        CREATESTRUCTW c;
        memcpy(&c, a, sizeof c);
        c.lpszName = name;
        c.lpszClass = atom ? reinterpret_cast<LPCWSTR>(a->lpszClass) : static_cast<LPCWSTR>(cls);
        return w(h, m, wp, reinterpret_cast<LPARAM>(&c));
    }
    case WM_SETTEXT: {
        Wide t(reinterpret_cast<LPCSTR>(lp));
        return w(h, m, wp, reinterpret_cast<LPARAM>(static_cast<LPCWSTR>(t)));
    }
    case WM_GETTEXT: {
        if (!wp || !lp) return 0;
        Buffer<WCHAR> b(wp);
        if (!b.p) return 0;
        LRESULT n = w(h, m, wp, reinterpret_cast<LPARAM>(b.p));
        Ansi t(b.p, n > 0 ? (int)n : 0);
        int k = t.len < (int)wp ? t.len : (int)wp - 1;
        memcpy(reinterpret_cast<LPSTR>(lp), static_cast<LPSTR>(t), k);
        reinterpret_cast<LPSTR>(lp)[k] = 0;
        return k;
    }
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR: {
        // Characters that come here, not through GetMessageW (modal loops of menus and message boxes): a DBCS
        // character arrives as two messages. Only the window's thread types, so one byte of memory is enough.
        static BYTE lead;
        BYTE b = (BYTE)wp;
        if (!lead && IsDBCSLeadByte(b)) {
            lead = b;
            return 0;
        }
        char s[2] = { (char)(lead ? lead : b), (char)b };
        int n = lead ? 2 : 1;
        lead = 0;
        return w(h, m, charW(s, n), lp);
    }
    case WM_IME_CHAR:
        return w(h, m, imeW(wp), lp);
    }
    return w(h, m, wp, lp);
}

inline LRESULT defAnsi(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_NCCREATE:
    case WM_CREATE: {
        // DefWindowProc sets the window text from the CREATESTRUCT.
        const CREATESTRUCTW* c = reinterpret_cast<const CREATESTRUCTW*>(lp);
        bool atom = IS_INTRESOURCE(c->lpszClass);
        Ansi name(c->lpszName), cls(atom ? nullptr : c->lpszClass);
        CREATESTRUCTA a;
        memcpy(&a, c, sizeof a);
        a.lpszName = name;
        a.lpszClass = atom ? reinterpret_cast<LPCSTR>(c->lpszClass) : static_cast<LPCSTR>(cls);
        return DefWindowProcA(h, m, wp, reinterpret_cast<LPARAM>(&a));
    }
    case WM_SETTEXT: {
        Ansi t(reinterpret_cast<LPCWSTR>(lp));
        return DefWindowProcA(h, m, wp, reinterpret_cast<LPARAM>(static_cast<LPCSTR>(t)));
    }
    case WM_GETTEXT: {
        if (!wp || !lp) return 0;
        Buffer<char> b(wp * 2 + 1);
        if (!b.p) return 0;
        LRESULT n = DefWindowProcA(h, m, wp * 2 + 1, reinterpret_cast<LPARAM>(b.p));
        return copyW(b.p, (int)n, reinterpret_cast<LPWSTR>(lp), (int)wp);
    }
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR: {
        char s[2];
        int n = charA((WCHAR)wp, s);
        if (n == 2) DefWindowProcA(h, m, (BYTE)s[0], lp);
        return DefWindowProcA(h, m, (BYTE)s[n - 1], lp);
    }
    case WM_IME_CHAR:
        return DefWindowProcA(h, m, imeA((WCHAR)wp), lp);
    }
    return DefWindowProcA(h, m, wp, lp);
}

}

#define THUNK9X_USER(ret, name, size, params, args, ...) THUNK9X_IN("user32.dll", ret, name, size, params, args, __VA_ARGS__)

THUNK9X_USER(ATOM, RegisterClassExW, 4, (const WNDCLASSEXW* w), (w), {
    WNDPROC proc = thunks9x::ansiProcFor(w->lpfnWndProc);
    if (!proc) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    thunks9x::Ansi menu(thunks9x::text(w->lpszMenuName)), name(thunks9x::text(w->lpszClassName));
    WNDCLASSEXA a;
    memcpy(&a, w, sizeof a);
    a.cbSize = sizeof a;
    a.lpfnWndProc = proc;
    a.lpszMenuName = thunks9x::orId(w->lpszMenuName, menu);
    a.lpszClassName = thunks9x::orId(w->lpszClassName, name);
    return RegisterClassExA(&a);
})

THUNK9X_USER(ATOM, RegisterClassW, 4, (const WNDCLASSW* w), (w), {
    WNDPROC proc = thunks9x::ansiProcFor(w->lpfnWndProc);
    if (!proc) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    thunks9x::Ansi menu(thunks9x::text(w->lpszMenuName)), name(thunks9x::text(w->lpszClassName));
    WNDCLASSA a;
    memcpy(&a, w, sizeof a);
    a.lpfnWndProc = proc;
    a.lpszMenuName = thunks9x::orId(w->lpszMenuName, menu);
    a.lpszClassName = thunks9x::orId(w->lpszClassName, name);
    return RegisterClassA(&a);
})

THUNK9X_USER(HWND, CreateWindowExW, 48,
             (DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param),
             (ex, cls, name, style, x, y, w, h, parent, menu, instance, param), {
                 thunks9x::Ansi c(thunks9x::text(cls)), n(name);
                 return CreateWindowExA(ex, thunks9x::orId(cls, c), n, style, x, y, w, h, parent, menu, instance, param);
             })

THUNK9X_USER(LRESULT, DefWindowProcW, 16, (HWND h, UINT m, WPARAM wp, LPARAM lp), (h, m, wp, lp), { return thunks9x::defAnsi(h, m, wp, lp); })

THUNK9X_USER(BOOL, GetMessageW, 16, (LPMSG m, HWND h, UINT first, UINT last), (m, h, first, last), {
    BOOL r = GetMessageA(m, h, first, last);
    if (r > 0) thunks9x::messageW(m, true);
    return r;
})

THUNK9X_USER(BOOL, PeekMessageW, 20, (LPMSG m, HWND h, UINT first, UINT last, UINT remove), (m, h, first, last, remove), {
    if (!PeekMessageA(m, h, first, last, remove)) return FALSE;
    thunks9x::messageW(m, (remove & PM_REMOVE) != 0);
    return TRUE;
})

// Characters (already UTF-16) go to ccc's W procedure directly; another window gets them back in ANSI.
THUNK9X_USER(LRESULT, DispatchMessageW, 4, (const MSG* m), (m), {
    if (!thunks9x::charMessage(m->message) && m->message != WM_IME_CHAR) return DispatchMessageA(m);
    if (WNDPROC w = thunks9x::wideProcOf(m->hwnd)) return w(m->hwnd, m->message, m->wParam, m->lParam);
    MSG a = *m;
    if (m->message == WM_IME_CHAR) {
        a.wParam = thunks9x::imeA((WCHAR)m->wParam);
        return DispatchMessageA(&a);
    }
    char s[2];
    int n = thunks9x::charA((WCHAR)m->wParam, s);
    if (n == 2) {
        a.wParam = (BYTE)s[0];
        DispatchMessageA(&a);
    }
    a.wParam = (BYTE)s[n - 1];
    return DispatchMessageA(&a);
})

// ccc posts and sends no messages with text.
THUNK9X_USER(BOOL, PostMessageW, 16, (HWND h, UINT m, WPARAM wp, LPARAM lp), (h, m, wp, lp), { return PostMessageA(h, m, wp, lp); })
THUNK9X_USER(LRESULT, SendMessageTimeoutW, 28, (HWND h, UINT m, WPARAM wp, LPARAM lp, UINT flags, UINT timeout, PDWORD_PTR result),
             (h, m, wp, lp, flags, timeout, result), { return SendMessageTimeoutA(h, m, wp, lp, flags, timeout, result); })

// ccc reads and sets styles and its user data, never the window procedure.
THUNK9X_USER(LONG, GetWindowLongW, 8, (HWND h, int i), (h, i), { return GetWindowLongA(h, i); })
THUNK9X_USER(LONG, SetWindowLongW, 12, (HWND h, int i, LONG v), (h, i, v), { return SetWindowLongA(h, i, v); })

THUNK9X_USER(BOOL, SetWindowTextW, 8, (HWND h, LPCWSTR t), (h, t), { return SetWindowTextA(h, thunks9x::Ansi(t)); })

THUNK9X_USER(int, GetClassNameW, 12, (HWND h, LPWSTR buf, int size), (h, buf, size), {
    char a[256];
    int n = GetClassNameA(h, a, sizeof a);
    return n ? thunks9x::copyW(a, n, buf, size) : 0;
})

THUNK9X_USER(HICON, LoadIconW, 8, (HINSTANCE i, LPCWSTR name), (i, name), {
    thunks9x::Ansi a(thunks9x::text(name));
    return LoadIconA(i, thunks9x::orId(name, a));
})

THUNK9X_USER(HCURSOR, LoadCursorW, 8, (HINSTANCE i, LPCWSTR name), (i, name), {
    thunks9x::Ansi a(thunks9x::text(name));
    return LoadCursorA(i, thunks9x::orId(name, a));
})

THUNK9X_USER(BOOL, AppendMenuW, 16, (HMENU menu, UINT flags, UINT_PTR id, LPCWSTR item), (menu, flags, id, item), {
    bool string = !(flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR));
    thunks9x::Ansi a(string ? item : nullptr);
    return AppendMenuA(menu, flags, id, string ? static_cast<LPCSTR>(a) : reinterpret_cast<LPCSTR>(item));
})

// ccc asks only for numbers (SPI_GETMOUSEVANISH).
THUNK9X_USER(BOOL, SystemParametersInfoW, 16, (UINT action, UINT n, PVOID p, UINT flags), (action, n, p, flags),
             { return SystemParametersInfoA(action, n, p, flags); })

THUNK9X_USER(BOOL, GetKeyboardLayoutNameW, 4, (LPWSTR name), (name), {
    char a[KL_NAMELENGTH];
    if (!GetKeyboardLayoutNameA(a)) return FALSE;
    thunks9x::copyW(a, -1, name, KL_NAMELENGTH);
    return TRUE;
})

THUNK9X_USER(SHORT, VkKeyScanW, 4, (WCHAR c), (c), {
    char s[2];
    BOOL lost = FALSE;
    return WideCharToMultiByte(CP_ACP, 0, &c, 1, s, 2, nullptr, &lost) == 1 && !lost ? VkKeyScanA(s[0]) : (SHORT)-1;
})

// The character of MAPVK_VK_TO_CHAR in UTF-16; the dead-key bit stays.
THUNK9X_USER(UINT, MapVirtualKeyW, 8, (UINT code, UINT type), (code, type), {
    UINT r = MapVirtualKeyA(code, type);
    if (type != MAPVK_VK_TO_CHAR || !(r & 0xFF)) return r;
    char c = (char)r;
    return (r & 0xFFFF8000u) | (thunks9x::charW(&c, 1) & 0x7FFF);
})

#undef THUNK9X_USER
#undef THUNK9X_SHELL
#undef THUNK9X_GDI
#undef THUNK9X_ADVAPI
#undef THUNK9X_IN
#undef THUNK9X
#undef THUNK9X_STR
#undef THUNK9X_STR2

// --- 4. The C++ library's mutex and condition variable ---

// A mutex: a count of threads that hold or want it, and a semaphore the waiting ones sleep on (a "benaphore").
// The owner fields follow the library's own mutex.c, which supports recursive and try-lock mutexes.
struct _Mtx_internal_imp_t {
    int type;
    volatile long users;
    HANDLE sem;
    long thread_id;
    int count;
};
static_assert(sizeof(_Mtx_internal_imp_t) <= _Mtx_internal_imp_size, "mutex too large");

// A condition variable: a list of waiters, each with an event of its own, guarded by a critical section.
struct Waiter9x {
    Waiter9x* next;
    HANDLE event;
    bool signaled;
};
struct _Cnd_internal_imp_t {
    CRITICAL_SECTION guard;
    Waiter9x* head;
    Waiter9x* tail;
};
static_assert(sizeof(_Cnd_internal_imp_t) <= _Cnd_internal_imp_size, "condition variable too large");

namespace thunks9x {
inline void rawLock(_Mtx_t m) {
    if (_InterlockedIncrement(&m->users) > 1) WaitForSingleObject(m->sem, INFINITE);
}
inline bool rawTryLock(_Mtx_t m) { return _InterlockedCompareExchange(&m->users, 1, 0) == 0; }
inline void rawUnlock(_Mtx_t m) {
    if (_InterlockedDecrement(&m->users) > 0) ReleaseSemaphore(m->sem, 1, nullptr);
}

inline int lockMutex(_Mtx_t m, const xtime* target) {
    long me = (long)GetCurrentThreadId();
    if ((m->type & ~_Mtx_recursive) == _Mtx_plain) {
        if (m->thread_id != me) {
            rawLock(m);
            m->thread_id = me;
        }
        ++m->count;
        return _Thrd_success;
    }
    bool got = false;
    if (!target) {
        if (m->thread_id != me) rawLock(m);
        got = true;
    }
    else if (target->sec < 0 || (target->sec == 0 && target->nsec <= 0)) got = m->thread_id == me || rawTryLock(m);
    else
        for (;;) {
            if (m->thread_id == me || rawTryLock(m)) {
                got = true;
                break;
            }
            xtime now;
            xtime_get(&now, TIME_UTC);
            if (_Xtime_diff_to_millis2(target, &now) == 0) break;
            Sleep(1);
        }
    if (got) {
        if (1 < ++m->count) {
            if ((m->type & _Mtx_recursive) != _Mtx_recursive) {
                --m->count;
                got = false;
            }
        }
        else m->thread_id = me;
    }
    if (got) return _Thrd_success;
    return !target || (target->sec == 0 && target->nsec == 0) ? _Thrd_busy : _Thrd_timedout;
}
}

extern "C" {

void __cdecl _Mtx_init_in_situ(_Mtx_t m, int type) {
    m->type = type;
    m->users = 0;
    m->sem = CreateSemaphoreA(nullptr, 0, 0x7FFFFFFF, nullptr);
    m->thread_id = -1;
    m->count = 0;
}

void __cdecl _Mtx_destroy_in_situ(_Mtx_t m) {
    if (m->sem) CloseHandle(m->sem);
}

int __cdecl _Mtx_init(_Mtx_t* m, int type) {
    *m = static_cast<_Mtx_t>(std::calloc(1, sizeof(_Mtx_internal_imp_t)));
    if (!*m) return _Thrd_nomem;
    _Mtx_init_in_situ(*m, type);
    return _Thrd_success;
}

void __cdecl _Mtx_destroy(_Mtx_t m) {
    if (!m) return;
    _Mtx_destroy_in_situ(m);
    std::free(m);
}

int __cdecl _Mtx_lock(_Mtx_t m) { return thunks9x::lockMutex(m, nullptr); }

int __cdecl _Mtx_trylock(_Mtx_t m) {
    xtime xt = { 0, 0 };
    return thunks9x::lockMutex(m, &xt);
}

int __cdecl _Mtx_timedlock(_Mtx_t m, const xtime* xt) {
    int r = thunks9x::lockMutex(m, xt);
    return r == _Thrd_busy ? _Thrd_timedout : r;
}

int __cdecl _Mtx_unlock(_Mtx_t m) {
    if (--m->count == 0) {
        m->thread_id = -1;
        thunks9x::rawUnlock(m);
    }
    return _Thrd_success;
}

int __cdecl _Mtx_current_owns(_Mtx_t m) { return m->count != 0 && m->thread_id == (long)GetCurrentThreadId(); }

void* __cdecl _Mtx_getconcrtcs(_Mtx_t m) { return m; }

void __cdecl _Mtx_clear_owner(_Mtx_t m) {
    m->thread_id = -1;
    --m->count;
}

void __cdecl _Mtx_reset_owner(_Mtx_t m) {
    m->thread_id = (long)GetCurrentThreadId();
    ++m->count;
}

void __cdecl _Cnd_init_in_situ(_Cnd_t c) {
    InitializeCriticalSection(&c->guard);
    c->head = c->tail = nullptr;
}

void __cdecl _Cnd_destroy_in_situ(_Cnd_t c) { DeleteCriticalSection(&c->guard); }

int __cdecl _Cnd_init(_Cnd_t* c) {
    *c = static_cast<_Cnd_t>(std::calloc(1, sizeof(_Cnd_internal_imp_t)));
    if (!*c) return _Thrd_nomem;
    _Cnd_init_in_situ(*c);
    return _Thrd_success;
}

void __cdecl _Cnd_destroy(_Cnd_t c) {
    if (!c) return;
    _Cnd_destroy_in_situ(c);
    std::free(c);
}

// The waiter joins the list before the mutex is released, so a signal sent after that cannot be missed.
static int ccc9x_wait(_Cnd_t c, _Mtx_t m, const xtime* target) {
    Waiter9x w = { nullptr, CreateEventA(nullptr, TRUE, FALSE, nullptr), false };
    if (!w.event) return _Thrd_error;
    EnterCriticalSection(&c->guard);
    if (c->tail) c->tail->next = &w;
    else c->head = &w;
    c->tail = &w;
    LeaveCriticalSection(&c->guard);

    _Mtx_clear_owner(m);
    thunks9x::rawUnlock(m);
    WaitForSingleObject(w.event, target ? (DWORD)_Xtime_diff_to_millis(target) : INFINITE);

    EnterCriticalSection(&c->guard);
    bool signaled = w.signaled;
    if (!signaled) {
        // Timed out: leave the list.
        Waiter9x* prev = nullptr;
        for (Waiter9x* p = c->head; p; prev = p, p = p->next)
            if (p == &w) {
                (prev ? prev->next : c->head) = w.next;
                if (c->tail == &w) c->tail = prev;
                break;
            }
    }
    LeaveCriticalSection(&c->guard);
    CloseHandle(w.event);

    thunks9x::rawLock(m);
    _Mtx_reset_owner(m);
    if (signaled || !target) return _Thrd_success;
    xtime now;
    xtime_get(&now, TIME_UTC);
    return _Xtime_diff_to_millis2(target, &now) == 0 ? _Thrd_timedout : _Thrd_success;
}

int __cdecl _Cnd_wait(_Cnd_t c, _Mtx_t m) { return ccc9x_wait(c, m, nullptr); }

int __cdecl _Cnd_timedwait(_Cnd_t c, _Mtx_t m, const xtime* xt) { return ccc9x_wait(c, m, xt); }

// The event is set while the guard is held: the waiter cannot leave (and close it) before that.
int __cdecl _Cnd_signal(_Cnd_t c) {
    EnterCriticalSection(&c->guard);
    if (Waiter9x* w = c->head) {
        c->head = w->next;
        if (!c->head) c->tail = nullptr;
        w->signaled = true;
        SetEvent(w->event);
    }
    LeaveCriticalSection(&c->guard);
    return _Thrd_success;
}

int __cdecl _Cnd_broadcast(_Cnd_t c) {
    EnterCriticalSection(&c->guard);
    for (Waiter9x* w = c->head; w;) {
        Waiter9x* next = w->next;
        w->signaled = true;
        SetEvent(w->event);
        w = next;
    }
    c->head = c->tail = nullptr;
    LeaveCriticalSection(&c->guard);
    return _Thrd_success;
}

}

// The first line of a CCC_TRACE: this file is included first, so this runs before main.cpp's other static constructors.
#include "trace.h"
static const int ccc9x_traceStart = (trace("process start: C runtime ready"), 0);

#endif
