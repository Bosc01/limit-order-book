// ITCH parser, reader and replay, on synthetic data only.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "itch/messages.hpp"
#include "itch/reader.hpp"
#include "itch/replay.hpp"
#include "tests/itch_synth.hpp"

using itch::Msg;
using itch::ParseStatus;
using itchtest::Bytes;
using itchtest::Stream;

namespace {

// Serves a byte vector in chunks of random size, to move the message
// boundaries around the reader's buffer.
struct MemSource {
    const Bytes&    data;
    std::mt19937_64 rng;
    std::size_t     max_chunk;
    std::size_t     pos = 0;
    int read(std::uint8_t* out, unsigned n) {
        const std::size_t k = std::min({std::size_t(1 + rng() % max_chunk), std::size_t(n),
                                        data.size() - pos});
        if (k == 0) return 0; // memcpy from an empty vector is undefined
        std::memcpy(out, data.data() + pos, k);
        pos += k;
        return int(k);
    }
};
using MemReader = itch::Reader<MemSource>;

struct ReadResult {
    std::vector<Msg> msgs;
    std::string      error;
};
ReadResult read_all(const Bytes& b, std::size_t max_chunk = 4096, std::uint64_t seed = 1) {
    MemSource  src{b, std::mt19937_64(seed), max_chunk};
    MemReader  in(src);
    ReadResult r;
    Msg        m;
    while (in.next(m) == MemReader::Status::Message) r.msgs.push_back(m);
    r.error = in.error();
    return r;
}

struct TempFile {
    std::string path;
    explicit TempFile(const std::string& name)
        : path((std::filesystem::temp_directory_path() /
                (name + std::to_string(std::random_device{}()) + ".gz")).string()) {}
    ~TempFile() { std::remove(path.c_str()); }
};

Msg first_message(const Stream& s) {
    Msg m;
    EXPECT_EQ(itch::parse(s.out.data() + 2, s.out.size() - 2, m), ParseStatus::Ok);
    return m;
}

} // namespace

TEST(ItchParse, FieldsOfEachBookMessage) {
    {
        Stream s;
        s.now = 0x123456789ABC;
        s.add(513, 0x0102030405060708, 'S', 70'000, 2'915'200, "ABCD");
        const Msg m = first_message(s);
        EXPECT_EQ(m.type, 'F');
        EXPECT_EQ(m.locate, 513);
        EXPECT_EQ(m.ts, 0x123456789ABCu);
        EXPECT_EQ(m.ref, 0x0102030405060708u);
        EXPECT_EQ(m.side, lob::Side::Ask);
        EXPECT_EQ(m.shares, 70'000u);
        EXPECT_EQ(m.price, 2'915'200u);
        EXPECT_STREQ(m.stock, "TEST");
    }
    {
        Stream s;
        s.exec(1, 5, 300);
        const Msg m = first_message(s);
        EXPECT_EQ(m.type, 'E');
        EXPECT_EQ(m.ref, 5u);
        EXPECT_EQ(m.shares, 300u);
        EXPECT_EQ(m.match, 1u);
        EXPECT_TRUE(m.printable);
    }
    {
        Stream s;
        s.exec_at(1, 5, 300, 'N', 1'234'500);
        const Msg m = first_message(s);
        EXPECT_EQ(m.type, 'C');
        EXPECT_FALSE(m.printable);
        EXPECT_EQ(m.price, 1'234'500u);
    }
    {
        Stream s;
        s.replace(1, 5, 6, 200, 999'900);
        const Msg m = first_message(s);
        EXPECT_EQ(m.ref, 5u);
        EXPECT_EQ(m.new_ref, 6u);
        EXPECT_EQ(m.shares, 200u);
        EXPECT_EQ(m.price, 999'900u);
    }
    {
        Stream s;
        s.cross(1, 5'000'000'000, 1'000'000, 'O');
        const Msg m = first_message(s);
        EXPECT_EQ(m.shares, 5'000'000'000u); // eight bytes, unlike the others
        EXPECT_EQ(m.price, 1'000'000u);
        EXPECT_EQ(m.code, 'O');
    }
    {
        Stream s;
        s.hidden_trade(1, 25, 1'000'100);
        const Msg m = first_message(s);
        EXPECT_EQ(m.shares, 25u);
        EXPECT_EQ(m.price, 1'000'100u);
        EXPECT_EQ(m.match, 1u);
    }
    {
        Stream s;
        s.trading(1, "AAPL", 'H');
        const Msg m = first_message(s);
        EXPECT_STREQ(m.stock, "AAPL");
        EXPECT_EQ(m.code, 'H');
    }
}

TEST(ItchParse, OnlyTheExactLengthIsAccepted) {
    std::vector<std::uint8_t> b(70, 0);
    for (int t = 0; t < 256; ++t) {
        const std::size_t want = itch::message_length(char(t));
        b[0]  = std::uint8_t(t);
        b[19] = 'B'; // a valid side for A and F
        b[31] = 'Y'; // a valid printable flag for C
        Msg m;
        for (std::size_t len = 1; len <= b.size(); ++len) {
            const ParseStatus st = itch::parse(b.data(), len, m);
            if (want == 0)        EXPECT_EQ(st, ParseStatus::UnknownType) << t;
            else if (len == want) EXPECT_EQ(st, ParseStatus::Ok) << char(t);
            else                  EXPECT_EQ(st, ParseStatus::BadLength) << char(t) << ' ' << len;
        }
    }
}

TEST(ItchParse, RejectsBadSideAndPrintable) {
    Stream s;
    s.add(1, 5, 'X', 10, 100);
    Msg m;
    EXPECT_EQ(itch::parse(s.out.data() + 2, 36, m), ParseStatus::BadField);
    Stream c;
    c.exec_at(1, 5, 10, 'Q', 100);
    EXPECT_EQ(itch::parse(c.out.data() + 2, 36, m), ParseStatus::BadField);
}

TEST(ItchReader, SameMessagesForAnyChunking) {
    const Bytes      day  = itchtest::synthetic_day();
    const ReadResult want = read_all(day, 1u << 20);
    ASSERT_EQ(want.error, "");
    ASSERT_GT(want.msgs.size(), 50u);
    for (std::size_t chunk = 1; chunk <= 64; ++chunk) {
        const ReadResult got = read_all(day, chunk, chunk);
        ASSERT_EQ(got.error, "") << chunk;
        ASSERT_EQ(got.msgs.size(), want.msgs.size()) << chunk;
        for (std::size_t i = 0; i < got.msgs.size(); ++i) {
            ASSERT_EQ(got.msgs[i].type, want.msgs[i].type) << chunk;
            ASSERT_EQ(got.msgs[i].ref, want.msgs[i].ref) << chunk;
        }
    }
}

TEST(ItchReader, EveryTruncationIsAnError) {
    const Bytes day = itchtest::synthetic_day();
    // Without the empty end message the last event ('S' code 'C') still ends
    // the file properly, so the two bytes of the marker are not cut here.
    for (std::size_t n = 0; n < day.size() - 2; ++n) {
        const Bytes cut(day.begin(), day.begin() + std::ptrdiff_t(n));
        ASSERT_NE(read_all(cut).error.find("truncated"), std::string::npos) << n;
    }
    EXPECT_EQ(read_all(Bytes(day.begin(), day.end() - 2)).error, "");
}

TEST(ItchReader, StopsAtABadLength) {
    Stream s;
    s.system('O');
    Bytes b = s.head('D', 1); // a delete that is one byte short
    b.resize(18, 0);
    s.raw(b);
    s.system('C');
    const ReadResult r = read_all(s.out);
    EXPECT_EQ(r.msgs.size(), 1u);
    EXPECT_EQ(r.error, "length 18 is wrong for type 'D' (after 1 messages)");
}

TEST(ItchReader, PassesOverUnknownTypesAndRejectsTrailingData) {
    Stream s;
    s.filler('z', 1, 5'000);
    s.system('C');
    s.end_marker();
    EXPECT_EQ(read_all(s.out).msgs.size(), 2u);
    EXPECT_EQ(read_all(s.out).error, "");
    s.out.push_back(0);
    EXPECT_NE(read_all(s.out).error.find("after the end-of-session"), std::string::npos);
}

TEST(ItchReader, DamagedGzipIsAnError) {
    TempFile whole("itch_whole"), cut("itch_cut");
    ASSERT_TRUE(itchtest::write_gz(whole.path, itchtest::synthetic_day()));
    std::filesystem::copy_file(whole.path, cut.path);
    std::filesystem::resize_file(cut.path, std::filesystem::file_size(cut.path) - 12);
    EXPECT_EQ(itch::replay_file(whole.path, {"SYNA"}).error, "");
    EXPECT_NE(itch::replay_file(cut.path, {"SYNA"}).error, "");
    EXPECT_NE(itch::replay_file(whole.path + ".missing", {"SYNA"}).error, "");
    EXPECT_NE(itch::replay_file(whole.path, {"NOSUCH"}).error, "");
}

TEST(ItchReplay, SyntheticDay) {
    TempFile f("itch_day");
    ASSERT_TRUE(itchtest::write_gz(f.path, itchtest::synthetic_day()));
    itch::FileRun run = itch::replay_file(f.path, {"SYNA", "SYNB"});
    ASSERT_EQ(run.error, "");
    EXPECT_EQ(run.unknown_types, 1u);

    const itch::Results& r = run.symbols[0].replayer->finish();
    EXPECT_EQ(r.faults(), 0u);
    const itch::Tally         c = r.continuous();
    const itchtest::Expected& e = itchtest::kDay;
    EXPECT_EQ(c.checked, e.checked);
    EXPECT_EQ(c.agreed, e.agreed);
    EXPECT_EQ(c.with_price, 1u);
    EXPECT_EQ(c.with_price_agreed, 1u);
    EXPECT_EQ(c.reasons[itch::kBehindOther], e.behind);
    EXPECT_EQ(c.reasons[itch::kBetterPrice], e.better);
    EXPECT_EQ(c.reasons[itch::kOutsideBand], e.outside_band);
    EXPECT_EQ(c.reasons[itch::kOffTick], e.off_tick);
    EXPECT_EQ(c.reasons[itch::kCrossedBook], e.crossed);
    EXPECT_EQ(r.phases[itch::kPreMarket].checked, 3u);
    EXPECT_EQ(r.phases[itch::kOpenCross].checked, 2u);
    EXPECT_EQ(r.phases[itch::kHaltCross].checked, 1u);
    EXPECT_EQ(r.phases[itch::kCloseCross].checked, 1u);
    EXPECT_EQ(r.phases[itch::kNotTrading].checked, 0u);
    EXPECT_EQ(r.adds_crossed, 2u);
    EXPECT_EQ(r.crossed_released, 2u);
    EXPECT_EQ(r.adds_outside_band, 1u);
    EXPECT_EQ(r.adds_off_tick, 1u);
    EXPECT_EQ(r.unknown_refs, 1u);
    EXPECT_EQ(r.messages['P'], 1u);
    EXPECT_EQ(r.messages['B'], 1u);
    EXPECT_GT(r.top_checks_while_crossed, 0u);
    // Only the bid that the opening cross filled in part is left.
    ASSERT_EQ(run.symbols[0].replayer->reference().size(), 1u);
    ASSERT_NE(run.symbols[0].replayer->reference().find(103), nullptr);
    EXPECT_EQ(run.symbols[0].replayer->reference().find(103)->qty, 40u);

    const auto& behind = r.examples[itch::kBehindOther];
    ASSERT_EQ(behind.size(), 1u);
    EXPECT_EQ(behind[0].ref, 107u);
    EXPECT_EQ(behind[0].front_ref, 106u);
    EXPECT_EQ(behind[0].shares_ahead, 70u);

    const itch::Results& b = run.symbols[1].replayer->finish();
    EXPECT_EQ(b.continuous().checked, 0u);
    EXPECT_EQ(run.symbols[1].replayer->engine().resting_orders(), 1u);
}

TEST(ItchReplay, ExecutionWhileHaltedIsCountedApart) {
    Stream s;
    s.trading(1, "T", 'T');
    s.add(1, 5, 'B', 10, 1'000'000);
    s.trading(1, "T", 'P');
    s.exec(1, 5, 5);
    s.exec_at(1, 5, 5, 'N', 1'000'000); // no cross trade follows
    itch::Replayer rp(1, 20'000);
    for (const Msg& m : read_all(s.out).msgs) rp.apply(m);
    const itch::Results& r = rp.finish();
    EXPECT_EQ(r.continuous().checked, 0u);
    EXPECT_EQ(r.phases[itch::kNotTrading].checked, 2u);
}

// Non-printable alone does not make a cross: the cross trade must carry the
// same timestamp. Otherwise the execution stays in the main number.
TEST(ItchReplay, NonPrintableOutsideACrossIsContinuous) {
    Stream s;
    s.now = 10;
    s.trading(1, "T", 'T');
    s.add(1, 5, 'B', 40, 1'000'000);
    s.system('Q');
    s.now = 20;
    s.exec_at(1, 5, 10, 'N', 1'000'000);
    s.now = 30;
    s.exec_at(1, 5, 10, 'N', 1'000'000);
    s.exec_at(1, 5, 10, 'N', 1'000'000);
    s.cross(1, 20, 1'000'000, 'C');
    s.now = 40;
    s.exec_at(1, 5, 10, 'N', 1'000'000); // the last message of the day
    itch::Replayer rp(1, 20'000);
    for (const Msg& m : read_all(s.out).msgs) rp.apply(m);
    const itch::Results& r = rp.finish();
    EXPECT_EQ(r.phases[itch::kRegular].checked, 2u);
    EXPECT_EQ(r.phases[itch::kRegular].non_printable_agreed, 2u);
    EXPECT_EQ(r.phases[itch::kCloseCross].checked, 2u);
}

TEST(ItchReplay, ReasonsForAnOrderBehindTheQueue) {
    Stream s;
    s.trading(1, "T", 'T');
    s.add(1, 50, 'S', 10, 1'000'000);
    s.add(1, 20, 'S', 30, 1'000'000);     // received before 50, displayed after
    s.add(1, 60, 'S', 30, 1'000'000);
    s.exec(1, 20, 10);                    // lowest reference
    s.exec_at(1, 60, 10, 'Y', 999'900);   // sold a cent lower than displayed
    s.exec_at(1, 60, 10, 'Y', 1'000'100); // a cent higher: explains nothing
    s.exec(1, 60, 10);
    s.exec(1, 50, 10);                    // agrees, and is not the lowest
    itch::Replayer rp(1, 20'000);
    for (const Msg& m : read_all(s.out).msgs) rp.apply(m);
    const itch::Tally t = rp.finish().continuous();
    EXPECT_EQ(t.reasons[itch::kBehindEarlier], 1u);
    EXPECT_EQ(t.reasons[itch::kBehindPriced], 1u);
    EXPECT_EQ(t.reasons[itch::kBehindOther], 2u);
    EXPECT_EQ(t.agreed, 1u);
    EXPECT_EQ(t.at_display, 3u);
    EXPECT_EQ(t.lowest_ref_first, 1u);
    EXPECT_EQ(t.alone, 0u);
}

// A random feed whose correct answers come from a linear search over every
// live order. A third of the executions name an arbitrary order instead of
// the first one, and the replay must count exactly those as disagreements.
TEST(ItchReplay, RandomFeedAgainstLinearSearch) {
    struct Live { std::uint64_t ref; bool bid; std::uint32_t price, qty; };
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        std::mt19937_64   rng(seed);
        auto              pick = [&](std::uint64_t n) { return rng() % n; };
        std::vector<Live> live; // in queue order
        std::uint64_t     next_ref = 1, checked = 0, agreed = 0;
        Stream            s;
        s.trading(1, "T", 'T');
        for (int i = 0; i < 4'000; ++i) {
            const auto op = pick(100);
            if (op < 45 || live.size() < 10) {
                // Bids stay below 100.00 and offers above it: no crossing.
                const bool bid = pick(2) != 0;
                const auto px  = std::uint32_t((bid ? 9'980 + pick(20) : 10'001 + pick(20)) * 100);
                live.push_back({next_ref, bid, px, std::uint32_t(1 + pick(50))});
                s.add(1, next_ref++, bid ? 'B' : 'S', live.back().qty, px);
                continue;
            }
            std::size_t k = pick(live.size());
            if (op < 60) {
                s.del(1, live[k].ref);
                live.erase(live.begin() + std::ptrdiff_t(k));
            } else if (op < 70) {
                const Live old = live[k];
                live.erase(live.begin() + std::ptrdiff_t(k));
                live.push_back({next_ref, old.bid, old.price, std::uint32_t(1 + pick(50))});
                s.replace(1, old.ref, next_ref++, live.back().qty, old.price);
            } else {
                auto first_on = [&](bool bid) {
                    std::size_t best = live.size();
                    for (std::size_t j = 0; j < live.size(); ++j)
                        if (live[j].bid == bid &&
                            (best == live.size() || (bid ? live[j].price > live[best].price
                                                         : live[j].price < live[best].price)))
                            best = j;
                    return best;
                };
                const bool cancel = op < 75;
                if (!cancel && pick(3) != 0) k = first_on(live[k].bid);
                const auto qty = std::uint32_t(1 + pick(live[k].qty));
                if (cancel) {
                    s.cancel(1, live[k].ref, qty);
                } else {
                    ++checked;
                    if (k == first_on(live[k].bid)) ++agreed;
                    s.exec(1, live[k].ref, qty);
                }
                live[k].qty -= qty;
                if (live[k].qty == 0) live.erase(live.begin() + std::ptrdiff_t(k));
            }
        }
        itch::Replayer rp(1, 20'000);
        for (const Msg& m : read_all(s.out).msgs) rp.apply(m);
        const itch::Results& r = rp.finish();
        ASSERT_EQ(r.faults(), 0u) << "seed " << seed;
        ASSERT_EQ(r.continuous().checked, checked) << "seed " << seed;
        ASSERT_EQ(r.continuous().agreed, agreed) << "seed " << seed;
        ASSERT_GT(agreed, 0u);
        ASSERT_LT(agreed, checked);
        ASSERT_EQ(rp.engine().resting_orders(), live.size()) << "seed " << seed;
    }
}

// Messages that are well formed but make no sense together: crossing adds,
// repeated and unknown references, zero and oversized share counts, prices
// off the tick and off the band, crosses and halts at random. The engine and
// the reference book must agree after every one.
TEST(ItchReplay, NonsenseFeedNeverSeparatesTheBooks) {
    std::uint64_t crossed = 0, bad = 0;
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        std::mt19937_64 rng(seed);
        auto            pick = [&](std::uint64_t n) { return rng() % n; };
        itch::Replayer  rp(1, 300);
        Stream          s;
        std::uint64_t   next_ref = 1;
        auto ref   = [&] { return next_ref - std::min(next_ref, pick(40)); };
        auto price = [&] {
            const auto r = pick(50);
            return std::uint32_t(r == 0 ? 0 : r == 1 ? 1'999'999'900 : r == 2 ? 10'050
                                 : (90 + pick(20)) * 100);
        };
        auto shares = [&] { return std::uint32_t(pick(30)); };
        for (int i = 0; i < 4'000; ++i) {
            switch (pick(12)) {
                case 0: case 1: case 2: case 3: case 4:
                    s.add(1, pick(50) ? next_ref++ : ref(), pick(2) ? 'B' : 'S', shares(), price());
                    break;
                case 5: s.del(1, ref()); break;
                case 6: s.cancel(1, ref(), shares()); break;
                case 7: s.replace(1, ref(), pick(50) ? next_ref++ : ref(), shares(), price()); break;
                case 8: case 9: s.exec(1, ref(), shares()); break;
                case 10: s.exec_at(1, ref(), shares(), pick(2) ? 'Y' : 'N', price()); break;
                default:
                    if (pick(2)) s.cross(1, 1, 100, "OCHX"[pick(4)]);
                    else         s.trading(1, "T", "THPQ"[pick(4)]);
            }
        }
        for (const Msg& m : read_all(s.out).msgs) rp.apply(m);
        const itch::Results& r = rp.finish();
        ASSERT_EQ(r.faults(), 0u) << "seed " << seed;
        crossed += r.adds_crossed;
        bad += r.bad_adds + r.bad_share_counts + r.unknown_refs;
    }
    EXPECT_GT(crossed, 1'000u);
    EXPECT_GT(bad, 1'000u);
}

TEST(ItchFuzz, RandomBytes) {
    std::mt19937_64 rng(99);
    for (int round = 0; round < 2'000; ++round) {
        Bytes junk(rng() % 600);
        for (auto& b : junk) b = std::uint8_t(rng());
        read_all(junk, 1 + rng() % 100, rng());
        // The parser alone, on an exact-size heap block so that ASan sees
        // any read past the end. Half the rounds use a real type.
        if (junk.empty()) continue;
        static const std::string types = "SRHYLVWKJhAFECXDUPQBINO";
        if (rng() % 2) {
            junk[0] = std::uint8_t(types[rng() % types.size()]);
            if (rng() % 2) junk.resize(itch::message_length(char(junk[0])), 0);
            junk.shrink_to_fit();
        }
        Msg m;
        itch::parse(junk.data(), junk.size(), m);
    }
}

// The synthetic day with a few bytes changed: most rounds still parse for a
// while, so damaged fields reach the replay.
TEST(ItchFuzz, DamagedDay) {
    const Bytes     day = itchtest::synthetic_day();
    std::mt19937_64 rng(7);
    std::uint64_t   applied = 0;
    for (int round = 0; round < 1'000; ++round) {
        Bytes b = day;
        for (std::uint64_t k = 1 + rng() % 4; k > 0; --k) b[rng() % b.size()] = std::uint8_t(rng());
        itch::Replayer rp(1, 2'007);
        for (const Msg& m : read_all(b, 1 + rng() % 200, rng()).msgs)
            if (m.type == 'S' || m.locate == 7) { rp.apply(m); ++applied; }
        ASSERT_EQ(rp.finish().faults(), 0u) << "round " << round;
    }
    EXPECT_GT(applied, 10'000u);
}
