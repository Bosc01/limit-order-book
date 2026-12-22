#pragma once
// One connection of an open-loop load: orders leave on a fixed schedule
// whether or not earlier ones were answered, and each latency runs from the
// time the schedule says the order was due, not from when send() ran. If the
// gateway or this client falls behind, the wait shows up in the latency.
//
// The gateway answers every order with one report, in order, so the k-th
// report belongs to the k-th order. That holds only without self-trade
// prevention (the gateway's default), which adds unsolicited cancels.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fcntl.h>
#include <optional>
#include <sys/select.h>
#include <sys/socket.h>
#include <vector>

#include "framing.hpp"
#include "protocol.hpp"

namespace lobnet {

struct OpenLoopPlan {
    std::chrono::steady_clock::time_point start; // when order 0 is due
    double                   interval_ns = 0;
    std::uint64_t            warmup_ops = 0;     // sent first, not measured
    std::uint64_t            measured_ops = 0;
    std::chrono::nanoseconds drain{0};           // wait after the last due time

    // Computed from the start each time, so rounding does not accumulate.
    std::chrono::steady_clock::time_point due(std::uint64_t k) const {
        return start + std::chrono::nanoseconds(
                           std::llround(double(k) * interval_ns));
    }
};

struct OpenLoopResult {
    bool          failed = false;         // connection lost or protocol error
    std::uint64_t sent = 0;               // handed to the kernel, with warmup
    std::uint64_t answered = 0;           // with warmup
    std::uint64_t answered_in_window = 0; // reports that arrived in the window
    std::vector<std::uint64_t> latency_ns;  // measured orders, due to report
    std::vector<std::uint64_t> send_lag_ns; // measured orders, due to send()
};

// Percentile over all `scheduled` orders. The ones never answered count as
// slower than every answered one, so a percentile that falls among them has
// no value instead of a flattering one. `sorted` holds the answered ones.
inline std::optional<double> percentile_us(const std::vector<std::uint64_t>& sorted,
                                           std::uint64_t scheduled, double q) {
    if (scheduled == 0) return std::nullopt;
    const auto i = static_cast<std::size_t>(q * double(scheduled - 1));
    if (i >= sorted.size()) return std::nullopt;
    return double(sorted[i]) / 1e3;
}

// Runs the plan on a connected socket. next_op(buf) encodes the next order
// into a std::uint8_t[128] and returns its size, or 0 on failure. Orders
// still queued behind schedule keep going out until the drain time ends.
template <class NextOp>
OpenLoopResult run_open_loop(int fd, const OpenLoopPlan& plan, NextOp&& next_op) {
    using Clock = std::chrono::steady_clock;
    using std::chrono::nanoseconds;
    OpenLoopResult r;
    const std::uint64_t total = plan.warmup_ops + plan.measured_ops;
    const auto window_from = plan.due(plan.warmup_ops);
    const auto window_to   = plan.due(total);
    const auto deadline    = window_to + plan.drain;
    r.latency_ns.reserve(plan.measured_ops);
    r.send_lag_ns.reserve(plan.measured_ops);

    if (fd >= FD_SETSIZE || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        r.failed = true;
        return r;
    }
    const auto ns = [](Clock::duration d) {
        return static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, std::chrono::duration_cast<nanoseconds>(d).count()));
    };

    FrameBuffer   frames;
    std::uint8_t  out[128];
    std::size_t   out_len = 0, out_pos = 0; // the order being written
    std::uint64_t started = 0;              // orders encoded so far

    while (r.answered < total) {
        auto now = Clock::now();
        if (now >= deadline) break;

        // Sleep until the next order is due, a report arrives, or a blocked
        // write can continue. pselect takes nanoseconds on Linux and macOS.
        const bool writing = out_pos < out_len;
        const auto wake = writing || started == total
                              ? deadline
                              : std::min(deadline, plan.due(started));
        const std::uint64_t wait = ns(wake - now);
        timespec ts{};
        ts.tv_sec  = static_cast<time_t>(wait / 1'000'000'000);
        ts.tv_nsec = static_cast<long>(wait % 1'000'000'000);
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(fd, &rd);
        if (writing) FD_SET(fd, &wr);
        const int ready = ::pselect(fd + 1, &rd, &wr, nullptr, &ts, nullptr);
        if (ready < 0) {
            if (errno == EINTR) continue;
            r.failed = true;
            return r;
        }

        if (ready > 0 && FD_ISSET(fd, &rd)) {
            std::uint8_t in[4096];
            const ssize_t n = ::recv(fd, in, sizeof(in), 0);
            now = Clock::now();
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                r.failed = true;
                return r;
            }
            if (n > 0) {
                bool ok = true;
                ok &= frames.feed(in, std::size_t(n),
                    [&](const std::uint8_t* body, std::size_t len) {
                        if (!decode_exec_report(body, len) || r.answered >= r.sent) {
                            ok = false;
                            return;
                        }
                        const std::uint64_t k = r.answered++;
                        if (k >= plan.warmup_ops)
                            r.latency_ns.push_back(ns(now - plan.due(k)));
                        if (now >= window_from && now < window_to)
                            ++r.answered_in_window;
                    });
                if (!ok) {
                    r.failed = true;
                    return r;
                }
            }
        }

        // One order per pass, so catching up never starves the reads.
        now = Clock::now();
        if (out_pos == out_len && started < total && plan.due(started) <= now) {
            out_len = next_op(out);
            out_pos = 0;
            if (out_len == 0) {
                r.failed = true;
                return r;
            }
            if (started >= plan.warmup_ops)
                r.send_lag_ns.push_back(ns(now - plan.due(started)));
            ++started;
        }
        if (out_pos < out_len) {
            const ssize_t n = ::send(fd, out + out_pos, out_len - out_pos, 0);
            if (n > 0) {
                out_pos += std::size_t(n);
                if (out_pos == out_len) ++r.sent;
            } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                       errno != ENOBUFS && errno != EINTR) {
                r.failed = true;
                return r;
            }
        }
    }
    return r;
}

} // namespace lobnet
