// The poller reports readable data with the tag it was given, reports room
// to write only while asked, and shows a closed peer as an event.
#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net/poller.hpp"

namespace {

TEST(Poller, ReadsWritesAndCloses) {
    int s[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, s), 0);
    ASSERT_EQ(::fcntl(s[0], F_SETFL, O_NONBLOCK), 0);
    lobnet::Poller p;
    ASSERT_TRUE(p.ok());
    int tag = 0;
    ASSERT_TRUE(p.add(s[0], &tag));
    EXPECT_EQ(p.wait(0), 0) << "idle, and writes are not watched";

    // Unread data is reported again: the poller is level-triggered.
    ASSERT_EQ(::write(s[1], "x", 1), 1);
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(p.wait(5000), 1);
        EXPECT_EQ(p.event(0).tag, &tag);
        EXPECT_TRUE(p.event(0).readable);
        EXPECT_FALSE(p.event(0).writable);
    }
    char buf[65536] = {};
    ASSERT_EQ(::read(s[0], buf, sizeof(buf)), 1);

    // Full socket: no event until the peer reads, then one for writing.
    while (::write(s[0], buf, sizeof(buf)) > 0) {}
    ASSERT_TRUE(p.watch_writes(s[0], &tag, true));
    EXPECT_EQ(p.wait(0), 0);
    ASSERT_EQ(::fcntl(s[1], F_SETFL, O_NONBLOCK), 0);
    while (::read(s[1], buf, sizeof(buf)) > 0) {}
    ASSERT_EQ(p.wait(5000), 1);
    EXPECT_EQ(p.event(0).tag, &tag);
    EXPECT_TRUE(p.event(0).writable);
    EXPECT_FALSE(p.event(0).readable);
    ASSERT_TRUE(p.watch_writes(s[0], &tag, false));
    EXPECT_EQ(p.wait(0), 0);

    ::close(s[1]);
    ASSERT_GE(p.wait(5000), 1);
    EXPECT_TRUE(p.event(0).readable || p.event(0).hangup);
    ::close(s[0]);
    EXPECT_EQ(p.wait(0), 0) << "a closed socket leaves the poller";
}

} // namespace
