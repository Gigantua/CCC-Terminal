#pragma once
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstdint>
#include <cstring>
#include "input.h"
#include "pacing.h"

namespace tabsocket {

struct Wire { int32_t pid, x, y; };

constexpr size_t MAX_FDS = 4;

// A tab with its pipes. The pipes of the tab it covers go along, and that tab's pid follows on its own: Wire stays as it
// is, because a hidden ccc of another build answers with it too.
inline bool send(int s, const Wire& w, const TabHandoff& h) {
    int fds[MAX_FDS] = { h.in, h.out, h.under.in, h.under.out };
    size_t bytes = (h.covers() ? 4 : 2) * sizeof(int);
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    iovec io = { const_cast<Wire*>(&w), sizeof w };
    alignas(cmsghdr) char control[CMSG_SPACE(MAX_FDS * sizeof(int))] = {};
    msghdr m = {};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = control;
    m.msg_controllen = CMSG_SPACE(bytes);
    cmsghdr* c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(bytes);
    std::memcpy(CMSG_DATA(c), fds, bytes);
    if (sendmsg(s, &m, flags) != (ssize_t)sizeof w) return false;
    int32_t under = (int32_t)os::processId(h.under.process);
    return !h.covers() || ::send(s, &under, sizeof under, flags) == (ssize_t)sizeof under;
}

// pid 0 carries no descriptors: the pointer of a tab dragged over this window (x = INT32_MIN: it left).
inline void hover(const sockaddr_un& address, socklen_t len, int type, int x, int y) {
    int c = socket(AF_UNIX, type, 0);
    if (c < 0) return;
    fcntl(c, F_SETFD, FD_CLOEXEC);
    fcntl(c, F_SETFL, O_NONBLOCK);
    Wire w = { 0, x, y };
    if (connect(c, reinterpret_cast<const sockaddr*>(&address), len) == 0) {
#ifdef MSG_NOSIGNAL
        ssize_t sent = ::send(c, &w, sizeof w, MSG_NOSIGNAL);
#else
        ssize_t sent = ::send(c, &w, sizeof w, 0);
#endif
        (void)sent;
    }
    close(c);
}

// Fills in the pipes and processes of h, if the message carries a tab.
inline bool receive(int s, Wire& w, TabHandoff& h) {
    iovec io = { &w, sizeof w };
    alignas(cmsghdr) char control[CMSG_SPACE(MAX_FDS * sizeof(int))] = {};
    msghdr m = {};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = control;
    m.msg_controllen = sizeof control;
    if (recvmsg(s, &m, MSG_WAITALL) != (ssize_t)sizeof w) return false;
    if (w.pid == 0) return true;
    cmsghdr* c = CMSG_FIRSTHDR(&m);
    if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) return false;
    bool covers = c->cmsg_len == CMSG_LEN(4 * sizeof(int));
    if (!covers && c->cmsg_len != CMSG_LEN(2 * sizeof(int))) return false;
    int fds[MAX_FDS] = { -1, -1, -1, -1 };
    std::memcpy(fds, CMSG_DATA(c), (covers ? 4 : 2) * sizeof(int));
    for (int fd : fds)
        if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    int32_t under = 0;
    if (covers && recv(s, &under, sizeof under, MSG_WAITALL) != (ssize_t)sizeof under) {
        for (int fd : fds) close(fd);
        return false;
    }
    h.in = fds[0];
    h.out = fds[1];
    h.process = os::openProcess((unsigned long)w.pid);
    if (covers) {
        h.under.in = fds[2];
        h.under.out = fds[3];
        h.under.process = os::openProcess((unsigned long)under);
    }
    return true;
}

inline bool give(const sockaddr_un& address, socklen_t len, int type, const TabHandoff& h) {
    int c = socket(AF_UNIX, type, 0);
    if (c < 0) return false;
    fcntl(c, F_SETFD, FD_CLOEXEC);
    timeval limit = { 5, 0 };
    Wire w = { (int32_t)os::processId(h.process), h.x, h.y };
    char accepted = 0;
    bool ok = setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) == 0 && connect(c, reinterpret_cast<const sockaddr*>(&address), len) == 0 &&
              send(c, w, h) && recv(c, &accepted, 1, 0) == 1 && accepted == 1;
    close(c);
    return ok;
}

template <class Place, class Hover>
inline void take(int listener, InputQueue& inputs, Place indexAt, Hover hovered) {
    int c = accept(listener, nullptr, nullptr);
    if (c < 0) return;
    fcntl(c, F_SETFD, FD_CLOEXEC);
    timeval limit = { 5, 0 };
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    Wire w = {};
    TabHandoff h;
    if (receive(c, w, h) && w.pid == 0) hovered(w.x, w.y);
    else if (h.in != os::NO_HANDLE) {
        h.x = w.x;
        h.y = w.y;
        h.index = indexAt(w.x, w.y);
        inputs.push(h);
        requestFrame();
        char accepted = 1;
        ::send(c, &accepted, 1, 0);
    }
    close(c);
}

}
