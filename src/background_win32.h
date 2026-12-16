#pragma once

// The hidden ccc on Windows: windows ask it with WM_COPYDATA and get a program like a tab dragged over from another window.
namespace background {

constexpr ULONG_PTR ASK_DATA = 0x63636377;

// Started as administrator: it must not use programs that are not, nor start the hidden ccc as one.
inline bool foreign() {
    HANDLE token;
    if (!winx::atLeast(6, 0) || !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD type = 0, size = 0;
    GetTokenInformation(token, (TOKEN_INFORMATION_CLASS)18 /* TokenElevationType */, &type, sizeof type, &size);
    CloseHandle(token);
    return type == 2 /* TokenElevationTypeFull */;
}

inline void registerClass(const wchar_t* name, WNDPROC procedure) {
    WNDCLASSW wc = {};
    wc.lpfnWndProc = procedure;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = name;
    RegisterClassW(&wc);
}

inline LRESULT CALLBACK replyProcedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto* given = reinterpret_cast<TabHandoff*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (msg != WM_COPYDATA || !given) return DefWindowProcW(h, msg, wp, lp);
    auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
    if (cd->dwData != Window::HANDOFF_DATA || cd->cbData != sizeof *given) return FALSE;
    std::memcpy(given, cd->lpData, sizeof *given);
    return TRUE;
}

// Asks the hidden ccc for a program, or with an empty command whether this window can use it.
inline Answer ask(const std::string& command, TabHandoff& given) {
    HWND to = autostart::hidden();
    if (!to) return NOBODY;
    // The program arrives at this window while SendMessageTimeoutW waits. One that comes later finds no window, and ends.
    registerClass(L"cccBackgroundReply", replyProcedure);
    HWND reply = CreateWindowExW(0, L"cccBackgroundReply", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!reply) return NOBODY;
    SetWindowLongPtrW(reply, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&given));
    Packet p(Msg::Warm);
    p.put(build()).put(environmentid::origin()).put(command);
    std::vector<char> body(p.bytes().begin() + 8, p.bytes().end());
    COPYDATASTRUCT cd = { ASK_DATA, (DWORD)body.size(), body.data() };
    DWORD_PTR answer = 0;
    if (!SendMessageTimeoutW(to, WM_COPYDATA, reinterpret_cast<WPARAM>(reply), reinterpret_cast<LPARAM>(&cd), SMTO_ABORTIFHUNG, 2000, &answer)) answer = NOBODY;
    DestroyWindow(reply);
    return (Answer)answer;
}

class Server {
public:
    Tabs tabs;

    // False: another hidden ccc runs already. One of another build makes way.
    bool claim() {
        if (!autostart::supported() || foreign()) return false;
        TabHandoff none;
        Answer a = ask(std::string(), none);
        if (a == READY || a == OTHER_ENVIRONMENT) return false;
        // One that is only slow to answer, or still starts, keeps its programs: it holds what is waited for below.
        if (a == OTHER_BUILD) autostart::stop();
        // Held until the process ends.
        HANDLE only = CreateMutexW(nullptr, FALSE, (L"cccBackground" + std::to_wstring(environmentid::hash(UserSettings::path().string()))).c_str());
        DWORD got = only ? WaitForSingleObject(only, 15000) : WAIT_FAILED;
        if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) return false;
        adoptLoginEnvironment();
        return true;
    }

    int run() {
        registerClass(autostart::HIDDEN_CLASS, procedure);
        // A top-level window that is never shown: a message-only one would not hear about changed variables.
        window = CreateWindowExW(WS_EX_TOOLWINDOW, autostart::HIDDEN_CLASS, autostart::name().c_str(), WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return 1;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        os::Thread([w = window] {
            while (PostMessageW(w, WM_KEEP, 0, 0)) waitForChange(false);
        }).detach();
        restart();
        autostart::announce();
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        autostart::announce();
        tabs.closeAll();
        return 0;
    }

private:
    static constexpr UINT WM_KEEP = WM_APP + 1, WM_ENVIRONMENT = WM_APP + 2;
    HWND window = nullptr;

    void restart() {
        tabs.setWarm(UserSettings::load().prewarm);
        tabs.keepWarm(std::string());
    }

    // The variables a program gets that Explorer starts now, whoever started this process. True if they changed.
    static bool adoptLoginEnvironment() {
        auto create = winx::proc<BOOL(WINAPI*)(void**, HANDLE, BOOL)>(L"userenv.dll", "CreateEnvironmentBlock");
        auto destroy = winx::proc<BOOL(WINAPI*)(void*)>(L"userenv.dll", "DestroyEnvironmentBlock");
        HANDLE token;
        if (!create || !destroy || !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token)) return false;
        void* block = nullptr;
        BOOL ok = create(&block, token, FALSE);
        CloseHandle(token);
        if (!ok) return false;
        uint32_t before = environmentid::current();
        std::vector<std::pair<std::wstring, std::wstring>> login;
        for (const wchar_t* e = static_cast<const wchar_t*>(block); *e; e += wcslen(e) + 1) {
            const wchar_t* eq = wcschr(e + 1, L'=');
            if (eq && !ccc::ieq(ccc::U(std::wstring(e, eq)), "APPDATA")) login.push_back({ std::wstring(e, eq), eq + 1 });
        }
        destroy(block);
        for (const std::string& e : os::environment())
            if (e[0] != '=' && !ccc::ieq(e.substr(0, 8), "APPDATA=")) os::setEnvironment(e.substr(0, e.find('=')), nullptr);
        for (auto& [name, value] : login) SetEnvironmentVariableW(name.c_str(), value.c_str());
        // The block leaves some values that name other variables as they are.
        for (auto& [name, value] : login) {
            if (value.find(L'%') == std::wstring::npos) continue;
            std::wstring expanded(32768, L'\0');
            DWORD n = ExpandEnvironmentStringsW(value.c_str(), &expanded[0], (DWORD)expanded.size());
            if (n && n <= expanded.size()) SetEnvironmentVariableW(name.c_str(), expanded.c_str());
        }
        return environmentid::current() != before;
    }

    LRESULT answer(HWND to, const COPYDATASTRUCT& cd) {
        if (cd.dwData != ASK_DATA) return NOBODY;
        std::vector<char> body(static_cast<const char*>(cd.lpData), static_cast<const char*>(cd.lpData) + cd.cbData);
        Unpacker u(body);
        if (u.get<uint32_t>() != build()) return OTHER_BUILD;
        if (u.get<uint32_t>() != environmentid::current()) return OTHER_ENVIRONMENT;
        std::string command = u.text<std::string>();
        TabHandoff h;
        if (!command.empty() && tabs.giveWarm(command, h)) {
            // Not SMTO_ABORTIFHUNG: the render thread that asked reads no messages, which counts as hung after 5 seconds.
            // If nobody takes it, closing its pipes ends it.
            Window::handOver(to, h, SMTO_NORMAL);
            closeHandoff(h);
            requestFrame();
        }
        return READY;
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_COPYDATA: return answer(reinterpret_cast<HWND>(wp), *reinterpret_cast<const COPYDATASTRUCT*>(lp));
        case WM_KEEP: tabs.keepWarm(std::string()); return 0;
        case autostart::WM_SETTINGS_CHANGED: restart(); return 0;
        case WM_SETTINGCHANGE:
            if (lp && !wcscmp(reinterpret_cast<const wchar_t*>(lp), L"Environment")) PostMessageW(window, WM_ENVIRONMENT, 0, 0);
            return 0;
        case WM_ENVIRONMENT:
            if (!adoptLoginEnvironment()) return 0;
            tabs.setWarm({});
            restart();
            return 0;
        case WM_CLOSE: DestroyWindow(window); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }

    static LRESULT CALLBACK procedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto* s = reinterpret_cast<Server*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        return s ? s->handle(msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    }
};

}
