#pragma once
// Windows 95 support for the 32-bit build, in the way of YY-Thunks: this file defines import symbols itself.
//
// 1. kernel32 functions that the static C runtime (and the C++ library) import but Windows 95 does not export.
//    For each, __imp__Name@N is defined here as a pointer to a thunk, so the linker takes it instead of the one in
//    kernel32.lib and Windows 95 finds nothing missing when it loads ccc. A thunk calls the real function when
//    kernel32 has it and emulates it otherwise; W functions that Windows 9x exports only as failing stubs (such as
//    GetCommandLineW, which the C runtime uses for wmain's arguments) are always emulated there.
// 2. The C++ library's mutex and condition variable (_Mtx_*, _Cnd_*). The library's own pick, on Windows before
//    Vista, is the Concurrency Runtime, which needs timer queues, SLists and more that Windows 95 lacks. These
//    are a counter with a semaphore (mutex) and a waiter list with an event per wait (condition variable), the
//    same on every Windows, built only on functions Windows 95 has.
//
// Only for 32-bit x86 Windows; compiled into main.cpp (the program is one translation unit).
#if defined(_WIN32) && defined(_M_IX86)

// The C runtime also calls IsProcessorFeaturePresent directly (not through __imp_), which would pull kernel32's
// import entry in: so this file defines that name too, and hides the SDK's declaration of it.
#define IsProcessorFeaturePresent IsProcessorFeaturePresent_sdk
#include <windows.h>
#undef IsProcessorFeaturePresent
#include <intrin.h>
#include <cstdlib>
#include <thr/xthreads.h>
#include <thr/xtimec.h>

// --- 1. kernel32 thunks ---

namespace thunks9x {

inline bool win9x() { return (GetVersion() & 0x80000000) != 0; }

// The real function, or null when this kernel32 lacks it. Cached; a race only looks it up twice. Windows 9x exports
// some W functions only as stubs that fail (or return nothing): those are always emulated there.
inline void* real(void* volatile* slot, const char* name) {
    void* p = *slot;
    if (!p) {
        bool stub = win9x() && name[lstrlenA(name) - 1] == 'W';
        p = stub ? nullptr : reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), name));
        *slot = p ? p : reinterpret_cast<void*>(1);
    }
    return p == reinterpret_cast<void*>(1) ? nullptr : p;
}

}

#define THUNK9X_STR2(x) #x
#define THUNK9X_STR(x) THUNK9X_STR2(x)

// Defines thunk ccc9x_Name and the import pointer __imp__Name@size. "body" emulates the function; the parameters
// are in scope by name.
#define THUNK9X(ret, name, size, params, args, ...)                                                            \
    static void* volatile ccc9x_real_##name;                                                                     \
    extern "C" ret WINAPI ccc9x_##name params {                                                                  \
        typedef ret(WINAPI * Fn) params;                                                                         \
        if (Fn f = reinterpret_cast<Fn>(thunks9x::real(&ccc9x_real_##name, #name))) return f args;               \
        __VA_ARGS__                                                                                              \
    }                                                                                                            \
    __pragma(warning(suppress : 4483)) extern "C" __declspec(selectany) void const* const __identifier(          \
        THUNK9X_STR(_imp__##name@size)) = reinterpret_cast<void const*>(&ccc9x_##name);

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

// Windows 95's FindFirstFileExW is missing; FindFirstFileW (through unicows.dll on 9x) gives the standard data.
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

#undef THUNK9X
#undef THUNK9X_STR
#undef THUNK9X_STR2

// --- 2. The C++ library's mutex and condition variable ---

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
