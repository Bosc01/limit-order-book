#pragma once
// Writes synthetic ITCH 5.0 streams for tests. The bytes are laid out here
// from the specification, not through the parser, so an offset error in one
// is not hidden by the same error in the other.
#include <zlib.h>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace itchtest {

using Bytes = std::vector<std::uint8_t>;

class Stream {
public:
    Bytes         out;
    std::uint64_t now = 0; // timestamp of the next message

    static void put(Bytes& b, std::uint64_t v, int bytes) {
        for (int i = bytes - 1; i >= 0; --i) b.push_back(std::uint8_t(v >> (8 * i)));
    }
    static void text(Bytes& b, std::string s, std::size_t width) {
        s.resize(width, ' ');
        b.insert(b.end(), s.begin(), s.end());
    }
    Bytes head(char type, std::uint16_t locate) {
        Bytes b{std::uint8_t(type)};
        put(b, locate, 2);
        put(b, 0, 2); // tracking number
        put(b, now, 6);
        return b;
    }
    void raw(const Bytes& payload) {
        put(out, payload.size(), 2);
        out.insert(out.end(), payload.begin(), payload.end());
    }
    // Any type whose body does not matter, padded with zeros to `len`.
    void filler(char type, std::uint16_t loc, std::size_t len) {
        Bytes b = head(type, loc);
        b.resize(len, 0);
        raw(b);
    }
    void end_marker() { put(out, 0, 2); }

    void system(char event) { Bytes b = head('S', 0); b.push_back(std::uint8_t(event)); raw(b); }
    void directory(std::uint16_t loc, const std::string& stock) {
        Bytes b = head('R', loc);
        text(b, stock, 8);
        b.resize(39, ' ');
        raw(b);
    }
    void trading(std::uint16_t loc, const std::string& stock, char state) {
        Bytes b = head('H', loc);
        text(b, stock, 8);
        text(b, std::string(1, state), 6);
        raw(b);
    }
    void add(std::uint16_t loc, std::uint64_t ref, char side, std::uint32_t shares,
             std::uint32_t price, const std::string& mpid = "") {
        Bytes b = head(mpid.empty() ? 'A' : 'F', loc);
        put(b, ref, 8);
        b.push_back(std::uint8_t(side));
        put(b, shares, 4);
        text(b, "TEST", 8);
        put(b, price, 4);
        if (!mpid.empty()) text(b, mpid, 4);
        raw(b);
    }
    void exec(std::uint16_t loc, std::uint64_t ref, std::uint32_t shares) {
        Bytes b = head('E', loc);
        put(b, ref, 8); put(b, shares, 4); put(b, ++match_, 8);
        raw(b);
    }
    void exec_at(std::uint16_t loc, std::uint64_t ref, std::uint32_t shares, char printable,
                 std::uint32_t price) {
        Bytes b = head('C', loc);
        put(b, ref, 8); put(b, shares, 4); put(b, ++match_, 8);
        b.push_back(std::uint8_t(printable));
        put(b, price, 4);
        raw(b);
    }
    void cancel(std::uint16_t loc, std::uint64_t ref, std::uint32_t shares) {
        Bytes b = head('X', loc);
        put(b, ref, 8); put(b, shares, 4);
        raw(b);
    }
    void del(std::uint16_t loc, std::uint64_t ref) { Bytes b = head('D', loc); put(b, ref, 8); raw(b); }
    void replace(std::uint16_t loc, std::uint64_t ref, std::uint64_t new_ref,
                 std::uint32_t shares, std::uint32_t price) {
        Bytes b = head('U', loc);
        put(b, ref, 8); put(b, new_ref, 8); put(b, shares, 4); put(b, price, 4);
        raw(b);
    }
    void hidden_trade(std::uint16_t loc, std::uint32_t shares, std::uint32_t price) {
        Bytes b = head('P', loc);
        put(b, 0, 8); b.push_back('B'); put(b, shares, 4);
        text(b, "TEST", 8); put(b, price, 4); put(b, ++match_, 8);
        raw(b);
    }
    void cross(std::uint16_t loc, std::uint64_t shares, std::uint32_t price, char type) {
        Bytes b = head('Q', loc);
        put(b, shares, 8); text(b, "TEST", 8); put(b, price, 4); put(b, ++match_, 8);
        b.push_back(std::uint8_t(type));
        raw(b);
    }
    void broken(std::uint16_t loc, std::uint64_t match) { Bytes b = head('B', loc); put(b, match, 8); raw(b); }

private:
    std::uint64_t match_ = 0;
};

// What the hand-written part of the synthetic day must produce.
struct Expected {
    std::uint64_t checked, agreed, behind, better, outside_band, off_tick, crossed;
};
inline constexpr Expected kDay{12, 6, 1, 1, 1, 1, 2};

// A short day for two symbols. SYNA has one of everything; SYNB is a copy
// of a few messages, to show that symbols do not mix.
inline Bytes synthetic_day() {
    Stream s;
    const std::uint16_t A = 7, B = 9;
    s.now = 1'000;
    s.system('O');
    s.directory(A, "SYNA");
    s.directory(B, "SYNB");
    s.directory(3, "OTHER");
    s.trading(A, "SYNA", 'T');
    s.trading(B, "SYNB", 'T');
    s.filler('Y', A, 20);
    s.filler('L', A, 26);
    s.filler('V', 0, 35);
    s.system('S');

    // Pre-market: two bids at one price, one behind them, two offers.
    s.now = 2'000;
    s.add(A, 101, 'B', 100, 100'000);
    s.add(A, 102, 'B', 100, 100'000, "MPID");
    s.add(A, 103, 'B', 50, 99'900);
    s.add(A, 104, 'S', 70, 100'200);
    s.add(A, 105, 'S', 70, 100'200);
    s.add(B, 201, 'B', 10, 50'000);
    s.exec(A, 101, 40);               // agree (1): partial, keeps its place
    s.cancel(A, 101, 10);             // still first
    s.exec(A, 101, 50);               // agree (2): fully filled
    s.exec(A, 102, 100);              // agree (3)

    // Opening cross: two non-printable executions, then the cross trade.
    s.now = 3'000;
    s.system('Q');
    s.exec_at(A, 103, 10, 'N', 99'950);
    s.exec_at(A, 104, 10, 'N', 99'950);
    s.cross(A, 20, 99'950, 'O');

    // Regular hours.
    s.now = 4'000;
    s.exec_at(A, 104, 60, 'Y', 100'150); // agree (4), at a better price
    s.replace(A, 105, 106, 70, 100'200); // same price: goes to the back
    s.add(A, 107, 'S', 30, 100'200);
    s.exec(A, 107, 10);               // disagree: 106 is ahead of it
    s.add(A, 108, 'S', 30, 100'300);
    s.exec(A, 108, 30);               // disagree: 106 has a better price
    s.replace(A, 106, 109, 70, 100'200); // now behind 107
    s.exec(A, 107, 20);               // agree (5)
    s.hidden_trade(A, 5, 100'100);

    // Outside the band, and between cents.
    s.add(A, 110, 'S', 10, 1'999'999'900);
    s.exec(A, 110, 10);               // disagree: outside the band
    s.add(A, 111, 'S', 10, 100'150);
    s.exec(A, 111, 10);               // disagree: not on a cent

    // Halt. Two buys arrive through the offer and only rest. The offer then
    // leaves, and they join the book in arrival order.
    s.trading(A, "SYNA", 'H');
    s.trading(A, "SYNA", 'Q');
    s.add(A, 112, 'B', 20, 100'300);
    s.add(A, 113, 'B', 20, 100'300);
    s.exec_at(A, 109, 10, 'N', 100'200);
    s.cross(A, 10, 100'200, 'H');
    s.trading(A, "SYNA", 'T');
    s.exec(A, 112, 5);                // disagree: held outside
    s.exec(A, 112, 5);                // disagree: held outside
    s.del(A, 109);
    s.exec(A, 112, 10);               // agree (6): 112 is ahead of 113
    s.cancel(A, 113, 5);
    s.filler('I', A, 50);
    s.filler('J', A, 35);
    s.filler('h', A, 21);
    s.filler('K', 0, 28);
    s.filler('W', 0, 12);
    s.filler('N', A, 20);
    s.filler('O', A, 48);
    s.filler('z', A, 17);             // not in the specification

    // Closing cross, then the end of the day.
    s.now = 5'000;
    s.system('M');
    s.exec_at(A, 113, 15, 'N', 100'300);
    s.cross(A, 15, 100'300, 'C');
    s.cross(B, 0, 0, 'C');
    s.broken(A, 1);
    s.del(A, 987'654);                // unknown reference
    s.system('E');
    s.system('C');
    s.end_marker();
    return s.out;
}

inline bool write_gz(const std::string& path, const Bytes& b) {
    gzFile f = gzopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = gzwrite(f, b.data(), unsigned(b.size())) == int(b.size());
    return gzclose(f) == Z_OK && ok;
}

} // namespace itchtest
