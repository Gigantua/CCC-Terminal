#pragma once
#include <cstring>
#include <string>
#include "../shell/util.h"

namespace clipboard {

inline bool put(UINT format, const void* data, size_t bytes) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return false;
    std::memcpy(GlobalLock(mem), data, bytes);
    GlobalUnlock(mem);
    if (SetClipboardData(format, mem)) return true;
    GlobalFree(mem);
    return false;
}

// Windows 9x does not convert between CF_UNICODETEXT and CF_TEXT: there ccc puts both, and reads CF_TEXT when the
// text has no Unicode form.
inline void set(HWND owner, const std::string& text) {
    std::wstring w = ccc::W(text);
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    put(CF_UNICODETEXT, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    if (winx::win9x()) {
        int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string a(n > 0 ? n : 1, '\0');
        if (n > 0) WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &a[0], n, nullptr, nullptr);
        put(CF_TEXT, a.c_str(), a.size());
    }
    CloseClipboard();
}

inline std::string get(HWND owner) {
    std::string out;
    if (!OpenClipboard(owner)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h))) { out = ccc::U(p); GlobalUnlock(h); }
    }
    else if (HANDLE a = GetClipboardData(CF_TEXT)) {
        if (const char* p = static_cast<const char*>(GlobalLock(a))) {
            int n = MultiByteToWideChar(CP_ACP, 0, p, -1, nullptr, 0);
            std::wstring w(n > 0 ? n : 1, L'\0');
            if (n > 0) MultiByteToWideChar(CP_ACP, 0, p, -1, &w[0], n);
            out = ccc::U(w.c_str());
            GlobalUnlock(a);
        }
    }
    CloseClipboard();
    return out;
}

}
