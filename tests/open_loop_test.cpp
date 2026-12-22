// The open-loop client against a scripted peer on a socketpair. A handful of
// orders per test: these check the accounting, not speed, and every timing
// assertion is a lower bound that a slow machine cannot break.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "net/open_loop.hpp"

using namespace lobnet;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

struct Pair {
    int client = -1, peer = -1;
    Pair() {
        int fds[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
            client = fds[0];
            peer   = fds[1];
        }
    }
    ~Pair() {
        ::close(client);
        ::close(peer);
    }
};

struct Orders { // encodes cancels with ids 1, 2, 3, ...
    std::uint64_t next = 1;
    std::size_t operator()(std::uint8_t (&buf)[128]) {
        return encode(buf, sizeof(buf), CancelMsg{next++});
    }
};

void read_orders(int fd, std::uint64_t n) {
    FrameBuffer   fb;
    std::uint64_t seen = 0;
    std::uint8_t  buf[256];
    while (seen < n) {
        const ssize_t k = ::recv(fd, buf, sizeof(buf), 0);
        if (k <= 0) return;
        fb.feed(buf, std::size_t(k), [&](const std::uint8_t*, std::size_t) { ++seen; });
    }
}

void answer(int fd, std::uint64_t n) {
    for (std::uint64_t i = 1; i <= n; ++i) {
        std::uint8_t buf[64];
        const auto len = encode(buf, sizeof(buf), ExecReportMsg{i, 0, ExecStatus::Unknown});
        if (::send(fd, buf, len, 0) < 0) return;
    }
}

OpenLoopPlan plan(double interval_ms, std::uint64_t warmup, std::uint64_t measured,
                  milliseconds drain) {
    OpenLoopPlan p;
    p.start        = steady_clock::now();
    p.interval_ns  = interval_ms * 1e6;
    p.warmup_ops   = warmup;
    p.measured_ops = measured;
    p.drain        = drain;
    return p;
}

// The peer answers nothing until it holds all 20 orders. Order k therefore
// waited at least until the last one was due, and its latency must say so. A
// closed loop would never have sent the second order.
TEST(OpenLoop, AStallIsChargedToEveryOrderDueDuringIt) {
    Pair s;
    std::thread peer([&] { read_orders(s.peer, 20); answer(s.peer, 20); });
    const auto r = run_open_loop(s.client, plan(2.0, 0, 20, milliseconds(20'000)), Orders{});
    peer.join();
    ASSERT_FALSE(r.failed);
    EXPECT_EQ(r.sent, 20u);
    EXPECT_EQ(r.answered, 20u);
    ASSERT_EQ(r.latency_ns.size(), 20u);
    EXPECT_EQ(r.send_lag_ns.size(), 20u);
    for (std::uint64_t k = 0; k < 20; ++k)
        EXPECT_GE(r.latency_ns[k], (19 - k) * 2'000'000) << "order " << k;
}

// A schedule that began 100 ms ago: the client is what is late, and both the
// latency and the send lag carry it.
TEST(OpenLoop, ALateClientIsChargedToo) {
    Pair s;
    std::thread peer([&] { read_orders(s.peer, 5); answer(s.peer, 5); });
    auto p = plan(1.0, 0, 5, milliseconds(20'000));
    p.start -= milliseconds(100);
    const auto r = run_open_loop(s.client, p, Orders{});
    peer.join();
    ASSERT_FALSE(r.failed);
    ASSERT_EQ(r.latency_ns.size(), 5u);
    ASSERT_EQ(r.send_lag_ns.size(), 5u);
    for (std::uint64_t k = 0; k < 5; ++k) {
        EXPECT_GE(r.send_lag_ns[k], (100 - k) * 1'000'000);
        EXPECT_GE(r.latency_ns[k], r.send_lag_ns[k]);
    }
}

TEST(OpenLoop, WarmupIsSentButNotMeasured) {
    Pair s;
    std::thread peer([&] { read_orders(s.peer, 10); answer(s.peer, 10); });
    const auto r = run_open_loop(s.client, plan(1.0, 4, 6, milliseconds(20'000)), Orders{});
    peer.join();
    ASSERT_FALSE(r.failed);
    EXPECT_EQ(r.answered, 10u);
    EXPECT_EQ(r.latency_ns.size(), 6u);
    EXPECT_EQ(r.send_lag_ns.size(), 6u);
}

TEST(OpenLoop, UnansweredOrdersAreCountedNotDropped) {
    Pair s;
    std::thread peer([&] { read_orders(s.peer, 10); answer(s.peer, 7); });
    const auto r = run_open_loop(s.client, plan(1.0, 0, 10, milliseconds(1000)), Orders{});
    peer.join();
    ASSERT_FALSE(r.failed);
    EXPECT_EQ(r.sent, 10u);
    EXPECT_EQ(r.answered, 7u);
    EXPECT_EQ(r.latency_ns.size(), 7u);
}

// Nobody reads, so the socket buffer fills and the rest never leave.
TEST(OpenLoop, ABlockedSocketLeavesOrdersUnsent) {
    Pair s;
    const int small = 2048;
    setsockopt(s.client, SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
    setsockopt(s.peer, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
    const auto r = run_open_loop(s.client, plan(0.001, 0, 5000, milliseconds(200)), Orders{});
    EXPECT_FALSE(r.failed);
    EXPECT_LT(r.sent, 5000u);
    EXPECT_EQ(r.answered, 0u);
}

TEST(OpenLoop, AClosedConnectionFails) {
    Pair s;
    ::shutdown(s.peer, SHUT_WR);
    EXPECT_TRUE(run_open_loop(s.client, plan(1.0, 0, 5, milliseconds(20'000)), Orders{}).failed);
}

TEST(OpenLoop, AReportNobodyAskedForFails) {
    Pair s;
    answer(s.peer, 1);
    auto p = plan(1.0, 0, 5, milliseconds(20'000));
    p.start += milliseconds(20'000); // nothing is due when the report arrives
    EXPECT_TRUE(run_open_loop(s.client, p, Orders{}).failed);
}

TEST(OpenLoop, PercentilesCountUnansweredAsSlowest) {
    const std::vector<std::uint64_t> v{1000, 2000, 3000, 4000}; // 4 of 5 answered
    EXPECT_EQ(percentile_us(v, 5, 0.5), 3.0);
    EXPECT_EQ(percentile_us(v, 5, 0.75), 4.0);
    EXPECT_FALSE(percentile_us(v, 5, 1.0).has_value());
    EXPECT_FALSE(percentile_us({}, 0, 0.5).has_value());
}

} // namespace
