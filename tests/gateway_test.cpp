// Gateway order ownership: each connection has its own order id space, and
// no client can cancel, amend, or detect another client's orders; a dropped
// connection's orders leave the book with it. Frames go straight into
// handle_frame(); exec reports are read back from the connection's outbox.
// No sockets are opened, except by the feed test at the end.
#include <gtest/gtest.h>

#include <cstdint>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "net/gateway.hpp"

using namespace lobnet;
using lob::Side;
using lob::Tif;

namespace {

// Every exec report queued for `c` since the last call.
std::vector<ExecReportMsg> replies(Connection& c) {
    std::vector<ExecReportMsg> out;
    FrameBuffer fb;
    EXPECT_TRUE(fb.feed(c.outbox.data(), c.outbox.size(),
                        [&](const std::uint8_t* body, std::size_t len) {
                            const auto m = decode_exec_report(body, len);
                            ASSERT_TRUE(m.has_value());
                            out.push_back(*m);
                        }));
    c.outbox.clear();
    return out;
}

// Sends one frame from `c` and returns the single exec report it produces.
template <class Msg>
ExecReportMsg request(Engine& book, Connection& c, const Msg& msg) {
    std::uint8_t buf[128];
    const auto n = encode(buf, sizeof(buf), msg);
    handle_frame(book, book.listener(), c, buf + kHeaderLen, n - kHeaderLen);
    EXPECT_FALSE(c.dead);
    const auto r = replies(c);
    EXPECT_EQ(r.size(), 1u);
    return r.empty() ? ExecReportMsg{} : r.back();
}

TEST(GatewayOwnership, ForeignOrderAnswersUnknownAndStaysOnBook) {
    Engine book;
    Connection a{.owner = 1}, b{.owner = 2};

    EXPECT_EQ(request(book, b, NewOrderMsg{7, 100, 10, Side::Bid, Tif::GTC}).status,
              ExecStatus::Accepted);

    // Client A names B's live id 7: the same answer as for an id nobody uses.
    const auto cancel = request(book, a, CancelMsg{7});
    EXPECT_EQ(cancel.id, 7u);
    EXPECT_EQ(cancel.status, ExecStatus::Unknown);
    EXPECT_EQ(request(book, a, CancelMsg{8}).status, ExecStatus::Unknown);
    EXPECT_EQ(request(book, a, ModifyMsg{7, 100, 1}).status, ExecStatus::Unknown);
    EXPECT_EQ(request(book, a, ModifyMsg{7, 120, 10}).status, ExecStatus::Unknown);

    // B's order is untouched, in size and price, and B still controls it.
    EXPECT_EQ(book.resting_orders(), 1u);
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.qty_at(Side::Bid, 100), 10u);
    EXPECT_EQ(request(book, b, CancelMsg{7}).status, ExecStatus::Canceled);
    EXPECT_EQ(book.resting_orders(), 0u);
}

TEST(GatewayOwnership, TwoClientsCanBothUseId1) {
    Engine book;
    Connection a{.owner = 1}, b{.owner = 2};

    // B's id 1 is not a duplicate of A's, so it is not rejected (which
    // would also tell B that A has an order 1 live).
    EXPECT_EQ(request(book, a, NewOrderMsg{1, 100, 10, Side::Bid, Tif::GTC}).status,
              ExecStatus::Accepted);
    EXPECT_EQ(request(book, b, NewOrderMsg{1, 105, 20, Side::Ask, Tif::GTC}).status,
              ExecStatus::Accepted);
    EXPECT_EQ(book.resting_orders(), 2u);

    // Each client's id 1 reaches that client's own order and nothing else.
    const auto mod = request(book, b, ModifyMsg{1, 104, 20});
    EXPECT_EQ(mod.id, 1u);
    EXPECT_EQ(mod.status, ExecStatus::Replaced);
    EXPECT_EQ(book.qty_at(Side::Ask, 104), 20u);
    EXPECT_EQ(book.qty_at(Side::Bid, 100), 10u);

    EXPECT_EQ(request(book, a, CancelMsg{1}).status, ExecStatus::Canceled);
    EXPECT_EQ(book.qty_at(Side::Bid, 100), 0u);
    EXPECT_EQ(book.qty_at(Side::Ask, 104), 20u);

    // Within one client's own id space a live id is still a duplicate.
    EXPECT_EQ(request(book, b, NewOrderMsg{1, 106, 5, Side::Ask, Tif::GTC}).status,
              ExecStatus::Rejected);
    EXPECT_EQ(request(book, b, MarketMsg{1, 5, Side::Bid}).status,
              ExecStatus::Rejected);
    EXPECT_EQ(book.qty_at(Side::Ask, 104), 20u);
}

TEST(GatewayOwnership, MappingLeavesWithTheOrder) {
    Engine book;
    FeedPublisher& feed = book.listener();
    Connection a{.owner = 1}, b{.owner = 2};
    // The id map holds exactly the orders on the book, after every step.
    auto in_sync = [&] { return feed.orders.size() == book.resting_orders(); };

    request(book, a, NewOrderMsg{5, 100, 10, Side::Ask, Tif::GTC});
    request(book, a, NewOrderMsg{6, 90, 10, Side::Bid, Tif::GTC});

    // Partial fill: A's 5 keeps resting with 6 open.
    EXPECT_EQ(request(book, b, NewOrderMsg{1, 100, 4, Side::Bid, Tif::IOC}).status,
              ExecStatus::Filled);
    EXPECT_TRUE(in_sync());
    EXPECT_EQ(book.qty_at(Side::Ask, 100), 6u);

    // Full fill of the remaining 6 by a market order: A's 5 is gone, and A
    // may use id 5 again.
    EXPECT_EQ(request(book, b, MarketMsg{2, 6, Side::Bid}).status, ExecStatus::Filled);
    EXPECT_TRUE(in_sync());
    EXPECT_EQ(request(book, a, CancelMsg{5}).status, ExecStatus::Unknown);
    EXPECT_EQ(request(book, a, NewOrderMsg{5, 110, 3, Side::Ask, Tif::GTC}).status,
              ExecStatus::Accepted);
    EXPECT_TRUE(in_sync());

    // IOC and FOK remainders never rest, so nothing is recorded for them.
    EXPECT_EQ(request(book, b, NewOrderMsg{3, 50, 5, Side::Bid, Tif::IOC}).status,
              ExecStatus::Canceled);
    EXPECT_EQ(request(book, b, NewOrderMsg{4, 110, 9, Side::Bid, Tif::FOK}).status,
              ExecStatus::Rejected);
    EXPECT_TRUE(in_sync());
    EXPECT_EQ(request(book, b, CancelMsg{3}).status, ExecStatus::Unknown);
    EXPECT_EQ(request(book, b, CancelMsg{4}).status, ExecStatus::Unknown);

    // A reprice that trades away completely leaves the book too.
    const auto mod = request(book, a, ModifyMsg{6, 110, 3});
    EXPECT_EQ(mod.status, ExecStatus::Filled);
    EXPECT_EQ(mod.filled, 3u);
    EXPECT_TRUE(in_sync());
    EXPECT_EQ(request(book, a, CancelMsg{6}).status, ExecStatus::Unknown);

    // Cancel removes the last one.
    request(book, b, NewOrderMsg{9, 80, 1, Side::Bid, Tif::GTC});
    EXPECT_EQ(request(book, b, CancelMsg{9}).status, ExecStatus::Canceled);
    EXPECT_EQ(book.resting_orders(), 0u);
    EXPECT_TRUE(in_sync());
}

TEST(GatewayOwnership, StpCancelReportsTheClientId) {
    Engine book(lob::Stp::CancelResting);
    FeedPublisher& feed = book.listener();
    std::vector<std::pair<lob::Owner, lob::OrderId>> killed;
    feed.on_unsolicited_cancel = [&](lob::OrderId client, lob::Owner owner) {
        killed.emplace_back(owner, client);
    };
    Connection a{.owner = 1}, b{.owner = 2};

    // Both use id 1. A's order gets engine id 2 (B's took 1), so only a
    // translated report names it 1.
    request(book, b, NewOrderMsg{1, 100, 10, Side::Bid, Tif::GTC});
    request(book, a, NewOrderMsg{1, 101, 10, Side::Bid, Tif::GTC});

    // A's sell crosses A's own bid first: STP kills it and A hears about it
    // under its own id 1. The sell then trades with B's bid.
    EXPECT_EQ(request(book, a, NewOrderMsg{2, 100, 4, Side::Ask, Tif::GTC}).status,
              ExecStatus::Filled);
    ASSERT_EQ(killed.size(), 1u);
    EXPECT_EQ(killed[0], std::make_pair(lob::Owner{1}, lob::OrderId{1}));
    EXPECT_EQ(feed.orders.size(), book.resting_orders());

    // A's id 1 is gone; B's id 1 is live with 6 left.
    EXPECT_EQ(request(book, a, CancelMsg{1}).status, ExecStatus::Unknown);
    EXPECT_EQ(book.qty_at(Side::Bid, 100), 6u);
    EXPECT_EQ(request(book, b, CancelMsg{1}).status, ExecStatus::Canceled);
    EXPECT_EQ(book.resting_orders(), 0u);
}

TEST(GatewayOwnership, SizeDownInPlaceThenFill) {
    Engine book;
    FeedPublisher& feed = book.listener();
    Connection a{.owner = 1}, b{.owner = 2};
    request(book, a, NewOrderMsg{5, 100, 10, Side::Ask, Tif::GTC});

    // Same price, smaller size: amended in place, keeping queue position. The
    // gateway must refresh its record of the open quantity, or the fill below
    // would leave a stale ownership entry behind.
    EXPECT_EQ(request(book, a, ModifyMsg{5, 100, 4}).status, ExecStatus::Replaced);
    EXPECT_EQ(book.qty_at(Side::Ask, 100), 4u);

    // Filling the 4 that remain takes the order off the book; its id mapping
    // goes with it, and A may reuse id 5.
    EXPECT_EQ(request(book, b, MarketMsg{1, 4, Side::Bid}).status, ExecStatus::Filled);
    EXPECT_EQ(book.resting_orders(), 0u);
    EXPECT_EQ(feed.orders.size(), 0u);
    EXPECT_EQ(request(book, a, NewOrderMsg{5, 100, 2, Side::Ask, Tif::GTC}).status,
              ExecStatus::Accepted);
}

TEST(GatewayOwnership, DisconnectCancelsOnlyThatClientsOrders) {
    Engine book;
    FeedPublisher& feed = book.listener();
    // B is the middle owner, so the cleanup must not reach A's or C's orders.
    Connection a{.owner = 1}, b{.owner = 2}, c{.owner = 3};

    request(book, a, NewOrderMsg{1, 90, 10, Side::Bid, Tif::GTC});
    request(book, b, NewOrderMsg{1, 95, 10, Side::Bid, Tif::GTC});
    request(book, b, NewOrderMsg{2, 105, 10, Side::Ask, Tif::GTC});
    request(book, b, NewOrderMsg{3, 104, 5, Side::Ask, Tif::GTC});
    request(book, c, NewOrderMsg{1, 110, 10, Side::Ask, Tif::GTC});

    // B's 2 is partly filled and B's 3 fully, so only 1 and 2 still rest.
    EXPECT_EQ(request(book, a, MarketMsg{2, 9, Side::Bid}).status, ExecStatus::Filled);
    EXPECT_EQ(book.qty_at(Side::Ask, 105), 6u);
    EXPECT_EQ(book.qty_at(Side::Ask, 104), 0u);
    EXPECT_EQ(book.resting_orders(), 4u);

    EXPECT_EQ(cancel_on_disconnect(book, feed, b.owner), 2u);
    EXPECT_EQ(book.qty_at(Side::Bid, 95), 0u);
    EXPECT_EQ(book.qty_at(Side::Ask, 105), 0u);
    EXPECT_EQ(book.resting_orders(), 2u);
    EXPECT_EQ(feed.orders.size(), book.resting_orders());

    // A's and C's orders are untouched, and their owners still control them.
    EXPECT_EQ(book.best_bid(), 90);
    EXPECT_EQ(book.best_ask(), 110);
    EXPECT_EQ(book.qty_at(Side::Bid, 90), 10u);
    EXPECT_EQ(book.qty_at(Side::Ask, 110), 10u);
    EXPECT_EQ(request(book, a, CancelMsg{1}).status, ExecStatus::Canceled);
    EXPECT_EQ(request(book, c, ModifyMsg{1, 110, 4}).status, ExecStatus::Replaced);
    EXPECT_EQ(cancel_on_disconnect(book, feed, b.owner), 0u);
    EXPECT_EQ(feed.orders.size(), book.resting_orders());
}

TEST(GatewayReports, MarketPartialFillIsPartialDone) {
    Engine book;
    Connection a{.owner = 1}, b{.owner = 2};
    request(book, a, NewOrderMsg{1, 100, 5, Side::Ask, Tif::GTC});

    const auto r = request(book, b, MarketMsg{1, 8, Side::Bid});
    EXPECT_EQ(r.status, ExecStatus::PartialDone);
    EXPECT_EQ(r.filled, 5u);
    EXPECT_EQ(request(book, b, MarketMsg{2, 3, Side::Bid}).status, ExecStatus::Canceled);
}

TEST(GatewayReports, RepriceThatTradesAwayIsFilled) {
    Engine book;
    FeedPublisher& feed = book.listener();
    Connection a{.owner = 1}, b{.owner = 2};
    request(book, a, NewOrderMsg{1, 100, 5, Side::Bid, Tif::GTC});
    request(book, b, NewOrderMsg{1, 103, 5, Side::Ask, Tif::GTC});

    const auto r = request(book, a, ModifyMsg{1, 103, 5});
    EXPECT_EQ(r.status, ExecStatus::Filled);
    EXPECT_EQ(r.filled, 5u);
    EXPECT_EQ(book.resting_orders(), 0u);
    EXPECT_EQ(feed.orders.size(), 0u);
}

TEST(GatewayReports, RepriceStoppedByStpIsCanceledNotReplaced) {
    Engine book(lob::Stp::RejectIncoming);
    FeedPublisher& feed = book.listener();
    Connection a{.owner = 1};
    request(book, a, NewOrderMsg{1, 105, 5, Side::Ask, Tif::GTC});
    request(book, a, NewOrderMsg{2, 100, 5, Side::Bid, Tif::GTC});

    // The reprice crosses A's own ask, so the engine drops the order.
    EXPECT_EQ(request(book, a, ModifyMsg{2, 105, 5}).status, ExecStatus::Canceled);
    EXPECT_EQ(request(book, a, CancelMsg{2}).status, ExecStatus::Unknown);
    EXPECT_EQ(book.qty_at(Side::Ask, 105), 5u);
    EXPECT_EQ(feed.orders.size(), book.resting_orders());
}

TEST(GatewayReports, FramesAfterAPoisonedFrameAreNotExecuted) {
    Engine book;
    Connection a{.owner = 1};
    std::vector<std::uint8_t> wire(128 * 3);
    std::size_t n = encode(wire.data(), 128, NewOrderMsg{1, 100, 5, Side::Bid, Tif::GTC});
    // An exec report is a gateway-to-client message; a client sending one
    // is a protocol violation.
    n += encode(wire.data() + n, 128, ExecReportMsg{9, 0, ExecStatus::Accepted});
    n += encode(wire.data() + n, 128, NewOrderMsg{2, 99, 5, Side::Bid, Tif::GTC});

    a.frames.feed(wire.data(), n, [&](const std::uint8_t* body, std::size_t len) {
        handle_frame(book, book.listener(), a, body, len);
    });
    EXPECT_TRUE(a.dead);
    EXPECT_EQ(book.resting_orders(), 1u);
    EXPECT_EQ(book.qty_at(Side::Bid, 99), 0u);
    const auto r = replies(a);
    ASSERT_EQ(r.size(), 1u); // the first order's report is still owed
    EXPECT_EQ(r[0].status, ExecStatus::Accepted);
}

// More datagrams than one queue holds, from trades and books mixed: a
// subscriber gets every one, in publishing order, with no sequence gap.
TEST(GatewayFeed, QueuedDatagramsArriveCompleteAndInOrder) {
    const int sub = ::socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_GE(sub, 0);
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    ASSERT_EQ(::bind(sub, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    ASSERT_EQ(::getsockname(sub, reinterpret_cast<sockaddr*>(&addr), &len), 0);
    const timeval wait{5, 0};
    ::setsockopt(sub, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));

    Engine book;
    ASSERT_TRUE(book.listener().open("127.0.0.1", ntohs(addr.sin_port)));
    Connection a{.owner = 1}, b{.owner = 2};
    // Each pair rests an order and trades it: book, trade, book.
    for (lob::OrderId id = 1; id <= 30; ++id) {
        request(book, a, NewOrderMsg{id, 100, 10, Side::Ask, Tif::GTC});
        request(book, b, NewOrderMsg{id, 100, 10, Side::Bid, Tif::GTC});
    }
    book.listener().flush();

    for (std::uint64_t seq = 1; seq <= 90; ++seq) {
        std::uint8_t buf[512];
        const ssize_t n = ::recv(sub, buf, sizeof(buf), 0);
        ASSERT_GT(n, ssize_t(kHeaderLen)) << "datagram " << seq;
        const std::uint8_t* body = buf + kHeaderLen;
        const std::size_t   size = std::size_t(n) - kHeaderLen;
        if (seq % 3 == 2) {
            const auto t = decode_trade(body, size);
            ASSERT_TRUE(t.has_value()) << "datagram " << seq;
            EXPECT_EQ(t->seq, seq);
        } else {
            const auto m = decode_book(body, size);
            ASSERT_TRUE(m.has_value()) << "datagram " << seq;
            EXPECT_EQ(m->seq, seq);
        }
    }
    ::close(sub);
}

} // namespace
