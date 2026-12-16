#pragma once
#include <poll.h>
#include <sys/file.h>
#include "tab_socket.h"

// The hidden ccc on Linux and macOS: windows ask it through a socket (autostart_posix.h) and get a program's pipes back.
namespace background {

// Another user's settings folder, as root under sudo: it must not use programs that are not root's.
inline bool foreign() {
    struct stat s;
    return stat(UserSettings::path().parent_path().c_str(), &s) == 0 && s.st_uid != geteuid();
}

// Asks the hidden ccc for a program, or with an empty command whether this window can use it.
inline Answer ask(const std::string& command, TabHandoff& given) {
    int s = autostart::request(command.empty() ? autostart::Ask::STATE : autostart::Ask::TAKE, command, build(), environmentid::origin());
    if (s < 0) return NOBODY;
    tabsocket::Wire w = {};
    int fds[2] = { -1, -1 };
    bool ok = tabsocket::receive(s, w, fds);
    ::close(s);
    if (!ok) return NOBODY;
    if (fds[0] >= 0) {
        given.in = fds[0];
        given.out = fds[1];
        given.process = os::openProcess((unsigned long)w.pid);
    }
    return (Answer)w.x;
}

class Server {
public:
    Tabs tabs;

    // False: another hidden ccc runs already. One of another build makes way.
    bool claim() {
        std::error_code ec;
        std::filesystem::path folder = UserSettings::path().parent_path();
        if (folder.empty()) return false;
        std::filesystem::create_directories(folder, ec);
        if (foreign()) return false;
        TabHandoff none;
        Answer a = ask(std::string(), none);
        if (a == READY || a == OTHER_ENVIRONMENT) return false;
        // One that is only slow to answer, or still starts, keeps its programs: it holds what is waited for below.
        if (a == OTHER_BUILD) autostart::stop();
        // Held until the process ends.
        int lock = ::open(autostart::file("background.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lock < 0) return false;
        for (int tries = 0; flock(lock, LOCK_EX | LOCK_NB) != 0; ++tries) {
            if (tries == 150) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        // Out of the group of the tab or terminal that started it, which may end before it.
        setsid();
        // Like a window opened from the desktop.
        Window::adoptLoginEnvironment(true);
        return true;
    }

    int run() {
        sockaddr_un at;
        if (!autostart::address(at) || pipe(wake) != 0) return 1;
        for (int fd : wake) { fcntl(fd, F_SETFD, FD_CLOEXEC); fcntl(fd, F_SETFL, O_NONBLOCK); }
        int session = -1;
        if (!Window::watchSession(session)) return 1;
        listener = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listener < 0) return 1;
        fcntl(listener, F_SETFD, FD_CLOEXEC);
        fcntl(listener, F_SETFL, O_NONBLOCK);
        // The lock says that no other hidden ccc uses it: what is there was left behind.
        unlink(at.sun_path);
        mode_t before = umask(0177);
        bool bound = bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0;
        umask(before);
        if (!bound || listen(listener, 8) != 0) return 1;
        os::Thread([fd = wake[1]] {
            for (char c = 0;; waitForChange(false))
                if (write(fd, &c, 1) < 0 && errno != EAGAIN && errno != EINTR) return;
        }).detach();
        restart();
        autostart::touch();
        while (!stopped) {
            pollfd p[3] = { { listener, POLLIN, 0 }, { wake[0], POLLIN, 0 }, { session, POLLIN, 0 } };
            if (poll(p, 3, -1) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (p[2].revents) Window::sessionEvents();
            if (p[1].revents) {
                char drained[64];
                while (read(wake[0], drained, sizeof drained) > 0) {}
            }
            if (p[0].revents) answer();
            if (!stopped) tabs.keepWarm(std::string());
        }
        close(listener);
        unlink(at.sun_path);
        autostart::touch();
        tabs.closeAll();
        // Without destructors: the thread above still waits on what they would destroy.
        _exit(0);
    }

private:
    int listener = -1, wake[2] = { -1, -1 };
    bool stopped = false;

    void restart() { tabs.setWarm(UserSettings::load().prewarm); }

    void answer() {
        int c = accept(listener, nullptr, nullptr);
        if (c < 0) return;
        fcntl(c, F_SETFL, 0);
        autostart::limit(c);
        autostart::Request r = {};
        std::string command;
        bool ok = recv(c, &r, sizeof r, MSG_WAITALL) == (ssize_t)sizeof r && r.size <= autostart::MAX_COMMAND;
        if (ok && r.size) {
            command.resize(r.size);
            ok = recv(c, &command[0], command.size(), MSG_WAITALL) == (ssize_t)command.size();
        }
        if (ok && r.what == autostart::Ask::RELOAD) restart();
        else if (ok && r.what == autostart::Ask::STOP) stopped = true;
        else if (ok) {
            tabsocket::Wire w = {};
            w.x = r.build != build() ? OTHER_BUILD : r.environment != environmentid::current() ? OTHER_ENVIRONMENT : READY;
            TabHandoff h;
            if (r.what == autostart::Ask::TAKE && w.x == READY && tabs.giveWarm(command, h)) {
                w.pid = (int32_t)os::processId(h.process);
                // If nobody takes it, closing its pipes ends it.
                tabsocket::send(c, w, h.in, h.out);
                closeHandoff(h);
            }
            else if (write(c, &w, sizeof w) < 0) {}
        }
        close(c);
    }
};

}
