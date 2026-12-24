#pragma once
// Socket readiness: epoll on Linux, kqueue on macOS, both level-triggered.
// Each socket is registered once with a pointer that comes back in its
// events; a null pointer marks the listener. Closing a socket removes it.
#include <cstddef>
#ifdef __linux__
#include <sys/epoll.h>
#else
#include <sys/event.h>
#include <sys/time.h>
#endif
#include <unistd.h>

namespace lobnet {

class Poller {
public:
    struct Event {
        void* tag;
        bool  readable, writable, hangup;
    };

#ifdef __linux__
    Poller() : fd_(::epoll_create1(0)) {}

    bool add(int fd, void* tag) { return control(EPOLL_CTL_ADD, fd, tag, EPOLLIN); }

    // Reports when fd can be written, as well as read, while `on`.
    bool watch_writes(int fd, void* tag, bool on) {
        return control(EPOLL_CTL_MOD, fd, tag, on ? EPOLLIN | EPOLLOUT : EPOLLIN);
    }

    // Events ready within timeout_ms, or -1 with errno set.
    int wait(int timeout_ms) { return ::epoll_wait(fd_, ready_, kMaxEvents, timeout_ms); }

    Event event(int i) const {
        const auto ev = ready_[i].events;
        return {ready_[i].data.ptr, (ev & EPOLLIN) != 0, (ev & EPOLLOUT) != 0,
                (ev & (EPOLLERR | EPOLLHUP)) != 0};
    }
#else
    Poller() : fd_(::kqueue()) {}

    bool add(int fd, void* tag) { return control(fd, tag, EVFILT_READ, EV_ADD); }

    // Reports when fd can be written, as well as read, while `on`.
    bool watch_writes(int fd, void* tag, bool on) {
        return control(fd, tag, EVFILT_WRITE, on ? EV_ADD : EV_DELETE);
    }

    // Events ready within timeout_ms, or -1 with errno set.
    int wait(int timeout_ms) {
        const timespec t{timeout_ms / 1000, (timeout_ms % 1000) * 1000000L};
        return ::kevent(fd_, nullptr, 0, ready_, kMaxEvents, &t);
    }

    // A closed or failed peer arrives as readable: recv() then says which,
    // after any bytes that came first.
    Event event(int i) const {
        return {ready_[i].udata, ready_[i].filter == EVFILT_READ,
                ready_[i].filter == EVFILT_WRITE, false};
    }
#endif

    ~Poller() { if (fd_ >= 0) ::close(fd_); }
    Poller(const Poller&)            = delete;
    Poller& operator=(const Poller&) = delete;

    bool ok() const { return fd_ >= 0; }

private:
    static constexpr int kMaxEvents = 256; // the rest are reported next time
    int fd_;
#ifdef __linux__
    bool control(int op, int fd, void* tag, unsigned events) {
        epoll_event ev{};
        ev.events   = events;
        ev.data.ptr = tag;
        return ::epoll_ctl(fd_, op, fd, &ev) == 0;
    }
    epoll_event ready_[kMaxEvents];
#else
    bool control(int fd, void* tag, short filter, unsigned short flags) {
        struct kevent ev;
        EV_SET(&ev, fd, filter, flags, 0, 0, tag);
        return ::kevent(fd_, &ev, 1, nullptr, 0, nullptr) == 0;
    }
    struct kevent ready_[kMaxEvents];
#endif
};

} // namespace lobnet
