// The engine from include/lob, unchanged, behind a few plain C functions that
// a web page can call. Built by demo/build.sh. check() is also compiled
// natively, to compare the two builds on the same orders.
#include <cstdint>
#include <memory>
#include <vector>

#include "lob/order_book.hpp"
#include "workload.hpp"

#ifdef __wasm__
#define EXPORT(name) extern "C" __attribute__((export_name(#name)))
#else
#define EXPORT(name) extern "C"
#endif

namespace {

using bench::Op;
using bench::OpKind;
using lob::Side;

constexpr int          kRows     = 8;           // price levels shown per side
constexpr int          kTape     = 10'000;      // trades kept: one visitor order, 9,999 shares, always fits
constexpr lob::OrderId kFirstOwn = 1'000'000'000; // ids of the visitor's orders

struct Trade {
    std::int32_t taker, maker, price, qty, taker_side;
};

Trade        tape[kTape];
std::int32_t trades = 0;
Side         taker_side;

struct Tape {
    void on_trade(lob::OrderId taker, lob::OrderId maker, lob::Price px, lob::Qty qty) {
        tape[trades++ % kTape] = {static_cast<std::int32_t>(taker), static_cast<std::int32_t>(maker),
                                  static_cast<std::int32_t>(px), static_cast<std::int32_t>(qty),
                                  static_cast<std::int32_t>(taker_side)};
    }
    void on_cancel(lob::OrderId, lob::Owner) {}
};

struct Hash { // FNV-1a over every trade, in order
    std::uint64_t value = 14695981039346656037ull;
    void add(std::uint64_t x) { value = (value ^ x) * 1099511628211ull; }
    void on_trade(lob::OrderId taker, lob::OrderId maker, lob::Price px, lob::Qty qty) {
        add(taker), add(maker), add(static_cast<std::uint64_t>(px)), add(qty);
    }
    void on_cancel(lob::OrderId, lob::Owner) {}
};

struct Result {
    std::int32_t kind, side, id, price, qty, filled, rested, ok;
};

template <class Book>
Result apply(Book& book, const Op& op) {
    taker_side = op.side;
    Result r{static_cast<std::int32_t>(op.kind), static_cast<std::int32_t>(op.side),
             static_cast<std::int32_t>(op.id), static_cast<std::int32_t>(op.price),
             static_cast<std::int32_t>(op.qty), 0, 0, 1};
    switch (op.kind) {
    case OpKind::Limit: {
        const auto s = book.submit_limit(op.id, op.side, op.price, op.qty, op.tif);
        r.filled = static_cast<std::int32_t>(s.filled), r.rested = s.rested, r.ok = !s.rejected;
        break;
    }
    case OpKind::Market:
        r.filled = static_cast<std::int32_t>(book.submit_market(op.id, op.side, op.qty));
        break;
    case OpKind::Cancel:
        r.ok = book.cancel(op.id);
        break;
    case OpKind::Modify: {
        const auto m = book.modify(op.id, op.price, op.qty);
        r.filled = static_cast<std::int32_t>(m.filled), r.rested = m.rested, r.ok = m.ok;
        break;
    }
    }
    return r;
}

std::unique_ptr<lob::OrderBookT<Tape>> book;
std::unique_ptr<bench::WorkloadGen>    flow;
lob::OrderId                           next_own;
Result                                 last;
std::int32_t                           rows[2][kRows][3]; // price, quantity, orders
std::int32_t                           own[2];            // quantity left, quantity ahead

std::vector<Op>                   bench_ops;
std::unique_ptr<lob::OrderBook>   bench_book;

} // namespace

EXPORT(reset) void reset(std::int32_t seed) {
    book     = std::make_unique<lob::OrderBookT<Tape>>();
    flow     = std::make_unique<bench::WorkloadGen>(static_cast<std::uint64_t>(seed));
    next_own = kFirstOwn;
    trades   = 0;
}

// Apply the next n made-up orders. Returns the last one and what happened to it.
EXPORT(step) const Result* step(std::int32_t n) {
    for (const Op& op : flow->generate(static_cast<std::size_t>(n))) last = apply(*book, op);
    return &last;
}

// The visitor's own order. price 0 is a market order. Returns like step().
EXPORT(place) const Result* place(std::int32_t side, std::int32_t price, std::int32_t qty) {
    last = apply(*book, Op{next_own++, price, static_cast<lob::Qty>(qty),
                           price ? OpKind::Limit : OpKind::Market, static_cast<Side>(side),
                           price ? lob::Tif::GTC : lob::Tif::IOC});
    return &last;
}

EXPORT(cancel) std::int32_t cancel(std::int32_t id) {
    return book->cancel(static_cast<lob::OrderId>(id));
}

// What is left of a resting order, and how much trades before it at its price.
EXPORT(queue) const std::int32_t* queue(std::int32_t side, std::int32_t id) {
    own[0] = own[1] = 0;
    lob::Price    level = lob::kNoPrice;
    std::uint64_t ahead = 0;
    bool          found = false;
    book->for_each_order(static_cast<Side>(side), [&](lob::OrderId o, lob::Price px, lob::Qty qty) {
        if (found) return;
        if (px != level) level = px, ahead = 0;
        if (o == static_cast<lob::OrderId>(id)) {
            found  = true;
            own[0] = static_cast<std::int32_t>(qty), own[1] = static_cast<std::int32_t>(ahead);
        }
        ahead += qty;
    });
    return own;
}

EXPORT(depth) const std::int32_t* depth() {
    for (int s = 0; s < 2; ++s) {
        const Side    side = static_cast<Side>(s);
        lob::Price    px[kRows];
        std::uint64_t qty[kRows];
        const int     n = book->top_levels(side, kRows, px, qty);
        for (int i = 0; i < kRows; ++i) {
            rows[s][i][0] = i < n ? static_cast<std::int32_t>(px[i]) : 0;
            rows[s][i][1] = i < n ? static_cast<std::int32_t>(qty[i]) : 0;
            rows[s][i][2] = i < n ? static_cast<std::int32_t>(book->orders_at(side, px[i])) : 0;
        }
    }
    return &rows[0][0][0];
}

EXPORT(tape_ptr) const Trade* tape_ptr() { return tape; }
EXPORT(trade_count) std::int32_t trade_count() { return trades; }
EXPORT(resting) std::int32_t resting() { return static_cast<std::int32_t>(book->resting_orders()); }
EXPORT(sound) std::int32_t sound() { return book->check_invariants() == nullptr; }

// The speed test: orders and the book are made first, so only matching is timed.
EXPORT(bench_prepare) void bench_prepare(std::int32_t n) {
    if (bench_ops.empty()) bench_ops = bench::WorkloadGen(42).generate(static_cast<std::size_t>(n));
    bench_book = std::make_unique<lob::OrderBook>();
}
EXPORT(bench_run) std::int32_t bench_run() {
    std::int32_t filled = 0;
    for (const Op& op : bench_ops) filled += apply(*bench_book, op).filled;
    return filled;
}

// One number for a whole run: every trade, then the final book.
EXPORT(check) double check(std::int32_t seed, std::int32_t n) {
    lob::OrderBookT<Hash> b;
    for (const Op& op : bench::WorkloadGen(static_cast<std::uint64_t>(seed)).generate(static_cast<std::size_t>(n)))
        apply(b, op);
    Hash h = b.listener();
    for (Side side : {Side::Bid, Side::Ask})
        b.for_each_order(side, [&](lob::OrderId id, lob::Price px, lob::Qty qty) {
            h.add(id), h.add(static_cast<std::uint64_t>(px)), h.add(qty);
        });
    if (b.check_invariants()) return -1;
    return static_cast<double>(h.value >> 11); // 53 bits fit a double exactly
}
