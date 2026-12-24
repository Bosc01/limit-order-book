// Order-entry client. Modes:
//   --auto N     deterministic random burst of N orders (seeded), then a
//                summary of exec-report statuses -- used by the smoke test
//   --clients N  N threads on N persistent connections, each running the
//                --auto mix closed loop for a fixed time, then one line of
//                throughput and round-trip percentiles -- used by
//                scripts/gateway_load.sh. With --rate R the clients instead
//                send R orders/s in total on a fixed schedule (open loop)
//                and latency runs from each order's scheduled send time
//   (default)    reads simple commands from stdin:
//                buy <px> <qty> | sell <px> <qty> | mkt <b|s> <qty>
//                cancel <id> | modify <id> <px> <qty> | quit
#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "framing.hpp"
#include "open_loop.hpp"
#include "protocol.hpp"

namespace {

int connect_to(const char* ip, std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { std::perror("socket"); return -1; }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) < 0) {
        std::perror("connect");
        return -1;
    }
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

bool send_all(int fd, const std::uint8_t* p, std::size_t n) {
    while (n > 0) {
        const ssize_t k = ::send(fd, p, n, 0);
        if (k < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += k;
        n -= std::size_t(k);
    }
    return true;
}

const char* status_name(lobnet::ExecStatus s) {
    switch (s) {
        case lobnet::ExecStatus::Accepted:    return "ACCEPTED";
        case lobnet::ExecStatus::Filled:      return "FILLED";
        case lobnet::ExecStatus::PartialRest: return "PARTIAL_REST";
        case lobnet::ExecStatus::PartialDone: return "PARTIAL_DONE";
        case lobnet::ExecStatus::Rejected:    return "REJECTED";
        case lobnet::ExecStatus::Canceled:    return "CANCELED";
        case lobnet::ExecStatus::Replaced:    return "REPLACED";
        case lobnet::ExecStatus::Unknown:     return "UNKNOWN_ID";
    }
    return "?";
}

// Drain pending exec reports; expect_at_least blocks until that many arrive.
int read_reports(int fd, lobnet::FrameBuffer& fb, int expect_at_least,
                 bool verbose, int counts[8]) {
    int seen = 0;
    std::uint8_t buf[4096];
    while (seen < expect_at_least) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        const bool ok = fb.feed(buf, std::size_t(n),
            [&](const std::uint8_t* body, std::size_t len) {
                const auto m = lobnet::decode_exec_report(body, len);
                if (!m) return;
                ++seen;
                ++counts[static_cast<int>(m->status)];
                if (verbose)
                    std::printf("  exec: id=%llu %s filled=%u\n",
                                (unsigned long long)m->id,
                                status_name(m->status), m->filled);
            });
        if (!ok) return -1;
    }
    return seen;
}

// The next op of the seeded auto-mode mix, encoded into buf. Returns the
// frame size, or 0 if encoding failed.
std::size_t next_op(std::mt19937_64& rng, std::uint64_t& next_id,
                    std::uint8_t (&buf)[128]) {
    const std::uint64_t r = rng() % 100;
    if (r < 60 || next_id < 10) { // passive-ish limit
        const lob::Side s = (rng() & 1) ? lob::Side::Ask : lob::Side::Bid;
        const lob::Price px =
            10'000 + (s == lob::Side::Bid ? -1 : 1) * lob::Price(1 + rng() % 8);
        return lobnet::encode(buf, sizeof(buf),
                              lobnet::NewOrderMsg{next_id++, px,
                                                  lob::Qty(1 + rng() % 100),
                                                  s, lob::Tif::GTC});
    }
    if (r < 75) { // aggressive limit
        const lob::Side s = (rng() & 1) ? lob::Side::Ask : lob::Side::Bid;
        const lob::Price px =
            10'000 + (s == lob::Side::Bid ? 1 : -1) * lob::Price(rng() % 3);
        return lobnet::encode(buf, sizeof(buf),
                              lobnet::NewOrderMsg{next_id++, px,
                                                  lob::Qty(1 + rng() % 50),
                                                  s, lob::Tif::GTC});
    }
    if (r < 85)
        return lobnet::encode(buf, sizeof(buf),
                              lobnet::MarketMsg{next_id++, lob::Qty(1 + rng() % 20),
                                                (rng() & 1) ? lob::Side::Ask
                                                            : lob::Side::Bid});
    if (r < 95)
        return lobnet::encode(buf, sizeof(buf),
                              lobnet::CancelMsg{1 + rng() % (next_id ? next_id : 1)});
    return lobnet::encode(buf, sizeof(buf),
                          lobnet::ModifyMsg{1 + rng() % (next_id ? next_id : 1),
                                            10'000 - lob::Price(1 + rng() % 5),
                                            lob::Qty(1 + rng() % 30)});
}

int run_auto(int fd, int n_orders, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    lobnet::FrameBuffer fb;
    int counts[8] = {0};
    std::uint64_t next_id = 1;
    std::uint8_t buf[128];
    // Wire-to-wire round trip per order: send() start to last byte of the
    // exec report, as the client experiences it. Includes both kernel
    // traversals, TCP, framing, the engine, and the report encode.
    std::vector<std::uint64_t> rtt_ns;
    rtt_ns.reserve(static_cast<std::size_t>(n_orders));

    for (int i = 0; i < n_orders; ++i) {
        const std::size_t len = next_op(rng, next_id, buf);
        if (!len) return 1;
        const auto t0 = std::chrono::steady_clock::now();
        if (!send_all(fd, buf, len)) return 1;
        if (read_reports(fd, fb, 1, false, counts) < 0) return 1;
        const auto t1 = std::chrono::steady_clock::now();
        rtt_ns.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
    }

    std::sort(rtt_ns.begin(), rtt_ns.end());
    auto pct = [&](double q) {
        return rtt_ns[static_cast<std::size_t>(q * double(rtt_ns.size() - 1))];
    };
    std::printf("auto mode: %d ops acknowledged\n", n_orders);
    if (!rtt_ns.empty())
        std::printf("wire-to-wire rtt (loopback): p50=%.1fus p90=%.1fus "
                    "p99=%.1fus p99.9=%.1fus max=%.1fus\n",
                    pct(0.5) / 1e3, pct(0.9) / 1e3, pct(0.99) / 1e3,
                    pct(0.999) / 1e3, double(rtt_ns.back()) / 1e3);
    for (int s = 0; s < 8; ++s)
        if (counts[s])
            std::printf("  %-13s %d\n",
                        status_name(static_cast<lobnet::ExecStatus>(s)), counts[s]);
    return 0;
}

// One round trip per connection before the next connects (a cancel of id 0
// answers Unknown) confirms the gateway accepted it, so the load starts with
// every client live and the listen backlog never fills. Empty on failure.
std::vector<int> connect_clients(const char* ip, std::uint16_t port, int clients) {
    std::vector<int> fds;
    for (int i = 0; i < clients; ++i) {
        const int fd = connect_to(ip, port);
        if (fd < 0) return {};
        fds.push_back(fd);
        lobnet::FrameBuffer fb;
        int counts[8] = {0};
        std::uint8_t buf[64];
        const auto len = lobnet::encode(buf, sizeof(buf), lobnet::CancelMsg{0});
        if (!send_all(fd, buf, len) || read_reports(fd, fb, 1, false, counts) < 0)
            return {};
    }
    return fds;
}

// Load mode: `clients` threads, each on its own persistent connection with
// its own seed (seed + thread index), each running the auto-mode mix closed
// loop: one op in flight per connection, the next sent when its exec report
// arrives. Ops acknowledged inside the measured window count toward
// throughput and the pooled round-trip percentiles; the warmup does not.
// The connections then close with their resting orders still on the book,
// which leaves those orders to the gateway's cancel-on-disconnect.
int run_load(const char* ip, std::uint16_t port, int clients, double warmup_s,
             double seconds, std::uint64_t seed) {
    using Clock = std::chrono::steady_clock;
    const std::vector<int> fds = connect_clients(ip, port, clients);
    if (fds.empty()) return 1;

    std::atomic<bool> measuring{false}, stop{false}, failed{false};
    std::vector<std::vector<std::uint64_t>> rtt_ns(fds.size());
    std::vector<std::uint64_t> acked(fds.size(), 1); // the connect round trip
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < fds.size(); ++t)
        threads.emplace_back([&, t] {
            std::mt19937_64 rng(seed + t);
            lobnet::FrameBuffer fb;
            int counts[8] = {0};
            std::uint64_t next_id = 1;
            std::uint8_t buf[128];
            while (!stop.load(std::memory_order_relaxed)) {
                const std::size_t len = next_op(rng, next_id, buf);
                const auto t0 = Clock::now();
                if (!len || !send_all(fds[t], buf, len) ||
                    read_reports(fds[t], fb, 1, false, counts) < 0) {
                    failed = true;
                    return;
                }
                const auto t1 = Clock::now();
                ++acked[t];
                if (measuring.load(std::memory_order_relaxed))
                    rtt_ns[t].push_back(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0)
                            .count()));
            }
        });

    std::this_thread::sleep_for(std::chrono::duration<double>(warmup_s));
    const auto m0 = Clock::now();
    measuring = true;
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    measuring = false;
    const auto m1 = Clock::now();
    stop = true;
    for (auto& th : threads) th.join();
    for (const int fd : fds) ::close(fd);
    if (failed) {
        std::fprintf(stderr, "load: a connection failed during the run\n");
        return 1;
    }

    std::vector<std::uint64_t> all;
    for (const auto& v : rtt_ns) all.insert(all.end(), v.begin(), v.end());
    if (all.empty()) return 1;
    std::sort(all.begin(), all.end());
    auto pct = [&](double q) {
        return double(all[static_cast<std::size_t>(q * double(all.size() - 1))]) / 1e3;
    };
    const double window = std::chrono::duration<double>(m1 - m0).count();
    std::printf("load: clients=%d seed=%llu window_s=%.3f ops=%zu ops_per_s=%.0f "
                "p50_us=%.1f p99_us=%.1f total_ops=%llu\n",
                clients, (unsigned long long)seed, window, all.size(),
                double(all.size()) / window, pct(0.5), pct(0.99),
                (unsigned long long)std::accumulate(acked.begin(), acked.end(),
                                                    std::uint64_t{0}));
    return 0;
}

// Open-loop mode: the same connections, seeds, and mix, but `rate` orders/s
// in total on a fixed schedule, split evenly over the clients and staggered
// so they do not all send at once. Percentiles cover every order due in the
// measured window; one that falls among orders still unanswered 2 s after
// the window prints as "none". send_lag_p99_us is how late this client's own
// sends were: when it is close to p99_us, the client is part of the delay.
int run_open(const char* ip, std::uint16_t port, int clients, double rate,
             double warmup_s, double seconds, std::uint64_t seed) {
    using Clock = std::chrono::steady_clock;
    std::signal(SIGPIPE, SIG_IGN); // a dropped connection is reported below
#ifdef __linux__
    prctl(PR_SET_TIMERSLACK, 1UL); // threads inherit it; the default is 50 us
#endif
    const std::vector<int> fds = connect_clients(ip, port, clients);
    if (fds.empty()) return 1;

    const double interval_ns = 1e9 * clients / rate;
    const auto   ops = [&](double s) {
        return static_cast<std::uint64_t>(std::llround(s * 1e9 / interval_ns));
    };
    const auto start = Clock::now() + std::chrono::milliseconds(50);
    std::vector<lobnet::OpenLoopResult> results(fds.size());
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < fds.size(); ++t)
        threads.emplace_back([&, t] {
            lobnet::OpenLoopPlan plan;
            plan.start = start + std::chrono::nanoseconds(std::llround(
                                     interval_ns * double(t) / clients));
            plan.interval_ns  = interval_ns;
            plan.warmup_ops   = ops(warmup_s);
            plan.measured_ops = ops(seconds);
            plan.drain        = std::chrono::seconds(2);
            std::mt19937_64 rng(seed + t);
            std::uint64_t   next_id = 1;
            results[t] = lobnet::run_open_loop(
                fds[t], plan,
                [&](std::uint8_t (&buf)[128]) { return next_op(rng, next_id, buf); });
        });
    for (auto& th : threads) th.join();
    for (const int fd : fds) ::close(fd);

    std::vector<std::uint64_t> latency, lag;
    std::uint64_t sent = 0, answered = 0, in_window = 0;
    for (const auto& r : results) {
        if (r.failed) {
            std::fprintf(stderr, "open: a connection failed during the run\n");
            return 1;
        }
        latency.insert(latency.end(), r.latency_ns.begin(), r.latency_ns.end());
        lag.insert(lag.end(), r.send_lag_ns.begin(), r.send_lag_ns.end());
        sent      += r.sent;
        answered  += r.answered;
        in_window += r.answered_in_window;
    }
    const std::uint64_t n = std::uint64_t(clients) * ops(seconds);
    const std::uint64_t all = n + std::uint64_t(clients) * ops(warmup_s);
    if (n == 0) {
        std::fprintf(stderr, "open: no orders fall in the measured window\n");
        return 1;
    }
    std::sort(latency.begin(), latency.end());
    std::sort(lag.begin(), lag.end());
    const auto pct = [n](const std::vector<std::uint64_t>& v, double q) {
        const auto us = lobnet::percentile_us(v, n, q);
        char text[32] = "none";
        if (us) std::snprintf(text, sizeof(text), "%.1f", *us);
        return std::string(text);
    };
    std::printf("open: clients=%d rate=%.0f seed=%llu window_s=%.3f scheduled=%llu "
                "unsent=%llu unanswered=%llu ops_per_s=%.0f p50_us=%s p99_us=%s "
                "p999_us=%s send_lag_p99_us=%s total_ops=%llu\n",
                clients, rate, (unsigned long long)seed, seconds,
                (unsigned long long)n, (unsigned long long)(all - sent),
                (unsigned long long)(sent - answered), double(in_window) / seconds,
                pct(latency, 0.5).c_str(), pct(latency, 0.99).c_str(),
                pct(latency, 0.999).c_str(), pct(lag, 0.99).c_str(),
                (unsigned long long)(answered + std::uint64_t(clients)));
    return 0;
}

int run_interactive(int fd) {
    lobnet::FrameBuffer fb;
    int counts[8] = {0};
    std::uint64_t next_id = 1;
    std::uint8_t buf[128];
    char line[256];

    std::printf("commands: buy <px> <qty> | sell <px> <qty> | mkt <b|s> <qty> | "
                "cancel <id> | modify <id> <px> <qty> | quit\n> ");
    while (std::fgets(line, sizeof(line), stdin)) {
        char cmd[16] = {0};
        long long a = 0, b2 = 0, c = 0;
        char sc = 0;
        std::size_t len = 0;
        if (std::sscanf(line, "%15s", cmd) != 1) { std::printf("> "); continue; }
        const std::string s = cmd;
        if (s == "quit") break;
        if ((s == "buy" || s == "sell") &&
            std::sscanf(line, "%*s %lld %lld", &a, &b2) == 2) {
            len = lobnet::encode(buf, sizeof(buf),
                lobnet::NewOrderMsg{next_id, a, lob::Qty(b2),
                                    s == "buy" ? lob::Side::Bid : lob::Side::Ask,
                                    lob::Tif::GTC});
            std::printf("  sent id=%llu\n", (unsigned long long)next_id);
            ++next_id;
        } else if (s == "mkt" && std::sscanf(line, "%*s %c %lld", &sc, &a) == 2) {
            len = lobnet::encode(buf, sizeof(buf),
                lobnet::MarketMsg{next_id++, lob::Qty(a),
                                  sc == 'b' ? lob::Side::Bid : lob::Side::Ask});
        } else if (s == "cancel" && std::sscanf(line, "%*s %lld", &a) == 1) {
            len = lobnet::encode(buf, sizeof(buf), lobnet::CancelMsg{std::uint64_t(a)});
        } else if (s == "modify" &&
                   std::sscanf(line, "%*s %lld %lld %lld", &a, &b2, &c) == 3) {
            len = lobnet::encode(buf, sizeof(buf),
                lobnet::ModifyMsg{std::uint64_t(a), b2, lob::Qty(c)});
        } else {
            std::printf("parse error\n> ");
            continue;
        }
        if (!len || !send_all(fd, buf, len)) return 1;
        if (read_reports(fd, fb, 1, true, counts) < 0) return 1;
        std::printf("> ");
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const char*   ip    = "127.0.0.1";
    std::uint16_t port  = 9001;
    int           autoN = 0;
    std::uint64_t seed  = 42;
    int           clients = 0;
    double        warmup  = 1.0, seconds = 5.0, rate = 0.0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--auto" && i + 1 < argc) autoN = atoi(argv[++i]);
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--port" && i + 1 < argc) port = std::uint16_t(atoi(argv[++i]));
        else if (a == "--clients" && i + 1 < argc) clients = atoi(argv[++i]);
        else if (a == "--warmup" && i + 1 < argc) warmup = atof(argv[++i]);
        else if (a == "--seconds" && i + 1 < argc) seconds = atof(argv[++i]);
        else if (a == "--rate" && i + 1 < argc) {
            rate = atof(argv[++i]);
            if (!(rate > 0)) { std::fprintf(stderr, "bad --rate value\n"); return 1; }
        }
        else { std::fprintf(stderr, "usage: order_client [--auto N] [--seed S] [--port P]\n"
                                    "       order_client --clients N [--rate ORDERS_PER_S] [--warmup S] [--seconds S] [--seed S] [--port P]\n"); return 1; }
    }
    if (rate > 0) {
        if (clients <= 0) { std::fprintf(stderr, "--rate needs --clients\n"); return 1; }
        return run_open(ip, port, clients, rate, warmup, seconds, seed);
    }
    if (clients > 0) return run_load(ip, port, clients, warmup, seconds, seed);

    const int fd = connect_to(ip, port);
    if (fd < 0) return 1;
    const int rc = autoN > 0 ? run_auto(fd, autoN, seed) : run_interactive(fd);
    ::close(fd);
    return rc;
}
