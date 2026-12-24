#pragma once
// Replays one day of ITCH messages through the matching engine, one engine
// per symbol, and asks a question at every visible execution the exchange
// reported: is the order it named the one our price-time priority would
// trade next? The feed is never edited to help the engine. Orders the engine
// cannot hold are parked beside it, and an execution of a parked order is a
// disagreement.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "itch/messages.hpp"
#include "itch/reader.hpp"
#include "lob/order_book.hpp"

namespace itch {

// The engine's tick is one cent. Feed prices carry four decimals.
inline constexpr std::uint32_t kTick = 100;

struct Order {
    std::uint64_t ref;
    lob::Side     side;
    std::uint32_t price; // feed units, four decimals
    std::uint32_t qty;
    std::uint64_t ts;    // when it joined the queue
};

// Reference book: std::map of price levels, each a std::list in arrival
// order. Built only from the feed and shares no code with the engine.
class RefBook {
public:
    bool add(const Order& o) {
        if (index_.count(o.ref) != 0) return false;
        Level& lvl = side(o.side)[key(o.side, o.price)];
        lvl.orders.push_back(o);
        lvl.total += o.qty;
        index_.emplace(o.ref, std::prev(lvl.orders.end()));
        return true;
    }

    const Order* find(std::uint64_t ref) const {
        const auto it = index_.find(ref);
        return it == index_.end() ? nullptr : &*it->second;
    }

    // Takes qty off the order, and the order off the book at zero. The order
    // keeps its place in the queue.
    void reduce(std::uint64_t ref, std::uint32_t qty) {
        const auto it = index_.find(ref);
        if (it == index_.end()) return;
        Order& o    = *it->second;
        auto&  book = side(o.side);
        auto   lvl  = book.find(key(o.side, o.price));
        qty         = std::min(qty, o.qty);
        lvl->second.total -= qty;
        o.qty -= qty;
        if (o.qty != 0) return;
        lvl->second.orders.erase(it->second);
        index_.erase(it);
        if (lvl->second.orders.empty()) book.erase(lvl);
    }

    std::uint32_t best(lob::Side s) const { // 0 when the side is empty
        const auto& b = side(s);
        return b.empty() ? 0 : b.begin()->second.orders.front().price;
    }

    std::uint64_t qty_at(lob::Side s, std::uint32_t price) const {
        const auto it = side(s).find(key(s, price));
        return it == side(s).end() ? 0 : it->second.total;
    }

    std::size_t size() const { return index_.size(); }

    // Every order on one side in priority order until f returns false.
    template <class F>
    void walk(lob::Side s, F&& f) const {
        for (const auto& [k, lvl] : side(s))
            for (const Order& o : lvl.orders)
                if (!f(o)) return;
    }

private:
    struct Level {
        std::list<Order> orders;
        std::uint64_t    total = 0;
    };
    using Levels = std::map<std::int64_t, Level>;

    // Best price sorts first on both sides.
    static std::int64_t key(lob::Side s, std::uint32_t price) {
        return s == lob::Side::Bid ? -std::int64_t(price) : std::int64_t(price);
    }
    Levels&       side(lob::Side s)       { return sides_[std::size_t(s)]; }
    const Levels& side(lob::Side s) const { return sides_[std::size_t(s)]; }

    std::array<Levels, 2>                                         sides_;
    std::unordered_map<std::uint64_t, std::list<Order>::iterator> index_;
};

// Why an execution did not match the engine's choice.
enum Reason {
    kBetterPrice,  // the engine holds a better-priced order on that side
    // Right price, but an order that appeared earlier is ahead of it:
    kBehindPriced, //   it traded at a better price than it displayed
    kBehindEarlier,//   its reference is the lowest at that price, so the
                   //   exchange received it first and displayed it later
    kBehindOther,  //   neither
    kOutsideBand,  // parked: price outside the engine's band
    kOffTick,      // parked: price not on a whole cent
    kCrossedBook,  // parked: it would have matched on arrival
    kUnknownOrder, // the feed never added this reference
    kEngineFill,   // the engine chose the order but the fill was wrong
    kReasons
};
inline constexpr const char* kReasonName[kReasons] = {
    "better_price_in_book", "behind_traded_at_better_price", "behind_received_earlier",
    "behind_other",         "outside_band",                  "off_tick",
    "held_crossed_book",    "unknown_order",                 "engine_fill_wrong"};

// How an execution is classified. The first three are continuous trading
// and make up the main number.
enum Phase {
    kPreMarket,   // before the feed's start-of-market-hours event
    kRegular,     // between the start- and end-of-market-hours events
    kAfterHours,  // after the end-of-market-hours event
    kOpenCross,   // non-printable, with the timestamp of a type O cross trade
    kCloseCross,  // the same, type C
    kHaltCross,   // the same, type H
    kNotTrading,  // no cross, but the stock was halted, paused or quoting
    kPhases
};
inline constexpr int kContinuousPhases = 3;
inline constexpr const char* kPhaseName[kPhases] = {
    "pre_market",    "regular_hours", "after_hours", "opening_cross",
    "closing_cross", "halt_cross",    "not_trading"};

struct Tally {
    std::uint64_t checked = 0, agreed = 0;
    // Parts of the above: C messages, and C messages marked non-printable.
    std::uint64_t with_price = 0, with_price_agreed = 0;
    std::uint64_t non_printable = 0, non_printable_agreed = 0;
    // Executions at the displayed price (E messages), and how many of them
    // named the lowest reference at the best visible price.
    std::uint64_t at_display = 0, lowest_ref_first = 0;
    // Executions with one visible order at the best price, where time
    // priority had nothing to decide.
    std::uint64_t alone = 0;
    std::array<std::uint64_t, kReasons> reasons{};

    void add(const Tally& t) {
        checked += t.checked;
        agreed += t.agreed;
        with_price += t.with_price;
        with_price_agreed += t.with_price_agreed;
        non_printable += t.non_printable;
        non_printable_agreed += t.non_printable_agreed;
        at_display += t.at_display;
        lowest_ref_first += t.lowest_ref_first;
        alone += t.alone;
        for (int i = 0; i < kReasons; ++i) reasons[i] += t.reasons[i];
    }
};

struct Disagreement {
    Reason        reason;
    Phase         phase; // for a non-printable C, the session: it may be in a cross
    char          type;  // E or C
    bool          printable;
    std::uint64_t ts, ref, match, shares;
    Order         order; // as it stood before the execution
    std::uint32_t exec_price;
    std::uint64_t front_ref; // the engine's choice, 0 for none
    Order         front;
    std::uint64_t orders_ahead, shares_ahead; // visible, in the feed's own book
};

struct Results {
    std::array<std::uint64_t, 256> messages{}; // by type, this symbol only
    std::array<Tally, kPhases>     phases{};
    std::array<std::vector<Disagreement>, kReasons> examples; // first few, continuous
    std::uint64_t agreed_past_parked = 0; // agreements with a better-priced parked order
    std::uint64_t adds = 0;               // A, F and the new half of U
    std::uint64_t adds_outside_band = 0, adds_off_tick = 0, adds_crossed = 0;
    std::uint64_t crossed_released = 0;   // later entered the engine
    std::uint64_t unknown_refs = 0;       // X D U E C naming no live order
    std::uint64_t bad_adds = 0;           // zero shares or price, reserved or repeated reference
    std::uint64_t bad_share_counts = 0;   // X E C of zero shares, or more than the order had
    std::uint64_t engine_add_errors = 0;  // the engine did not simply rest an add
    std::uint64_t top_checks = 0, top_mismatches = 0;
    std::uint64_t top_checks_while_crossed = 0;
    std::uint64_t front_checks = 0, front_mismatches = 0;
    std::uint64_t full_checks = 0, full_mismatches = 0;

    struct Cross { char type; std::uint64_t ts, shares; std::uint32_t price; };
    std::vector<Cross> crosses;

    Tally continuous() const {
        Tally t;
        for (int p = 0; p < kContinuousPhases; ++p) t.add(phases[p]);
        return t;
    }
    // Anything here means the engine or the replay is wrong, not that the
    // exchange follows a different rule.
    std::uint64_t faults() const {
        std::uint64_t fill = 0;
        for (const Tally& t : phases) fill += t.reasons[kEngineFill];
        return fill + engine_add_errors + top_mismatches + front_mismatches + full_mismatches;
    }
};

struct FillTape {
    struct Fill { lob::OrderId maker; lob::Price px; lob::Qty qty; };
    std::vector<Fill> fills;
    void on_trade(lob::OrderId, lob::OrderId maker, lob::Price px, lob::Qty qty) {
        fills.push_back({maker, px, qty});
    }
    void on_cancel(lob::OrderId, lob::Owner) {}
};

class Replayer {
public:
    static constexpr std::uint64_t kFullCheckEvery = 1000; // book-changing messages
    static constexpr std::size_t   kExamples       = 3;    // per reason

    // The engine's band is [lo, hi) in cents.
    Replayer(lob::Price lo, lob::Price hi, std::FILE* log = nullptr)
        : lo_(lo), hi_(hi), log_(log),
          engine_(lob::Stp::None, 1u << 17, lo, hi) {}

    // A message about this symbol, or a system event.
    void apply(const Msg& m) {
        if (m.type == 'S') {
            if (m.code == 'Q') session_ = kRegular;
            if (m.code == 'M') session_ = kAfterHours;
            return;
        }
        ++r_.messages[std::uint8_t(m.type)];
        switch (m.type) {
            case 'H': trading_ = m.code == 'T'; return;
            case 'Q':
                r_.crosses.push_back({m.code, m.ts, m.shares, m.price});
                cross_done(m);
                return;
            case 'A':
            case 'F':
                add({m.ref, m.side, m.price, std::uint32_t(m.shares), m.ts});
                settle(m.side, m.price);
                return;
            case 'X':
            case 'D':
            case 'U':
            case 'E':
            case 'C': break;
            default: return; // no effect on the visible book
        }

        const Order* live = ref_.find(m.ref);
        if (live == nullptr) {
            ++r_.unknown_refs;
            if (m.type == 'E' || m.type == 'C') {
                Tally& t = tally_for(m);
                count(t, m);
                ++t.reasons[kUnknownOrder];
            }
            return;
        }
        const Order o = *live;
        if (m.type == 'E' || m.type == 'C') {
            execute(m, o);
        } else {
            if (m.type == 'X' && (m.shares == 0 || m.shares > o.qty)) ++r_.bad_share_counts;
            take_off(o, m.type == 'X' ? std::uint32_t(std::min<std::uint64_t>(m.shares, o.qty))
                                      : o.qty);
        }
        if (m.type == 'U') {
            // The old order has left the engine but a held order it was
            // blocking must get in before the new one does.
            release_held();
            add({m.new_ref, o.side, m.price, std::uint32_t(m.shares), m.ts});
            settle(o.side, m.price);
        }
        settle(o.side, o.price);
    }

    const Results& finish() {
        flush_pending(pending_phase_);
        full_check();
        return r_;
    }

    lob::Price     band_lo() const { return lo_; }
    lob::Price     band_hi() const { return hi_; }
    const RefBook& reference() const { return ref_; }
    auto&          engine() { return engine_; }

private:
    // A feed reference never reaches this: add() rejects the top bit.
    static constexpr lob::OrderId kTaker = lob::OrderId{1} << 63;

    static lob::Side other(lob::Side s) {
        return s == lob::Side::Bid ? lob::Side::Ask : lob::Side::Bid;
    }
    static lob::Price tick(std::uint32_t price) { return lob::Price(price / kTick); }

    bool crosses(const Order& o) const {
        if (o.side == lob::Side::Bid)
            return engine_.best_ask() != lob::kNoPrice && tick(o.price) >= engine_.best_ask();
        return engine_.best_bid() != lob::kNoPrice && tick(o.price) <= engine_.best_bid();
    }

    void park(const Order& o, Reason why) {
        parked_.add(o);
        why_parked_[o.ref] = why;
    }

    void rest(const Order& o) {
        const auto s = engine_.submit_limit(o.ref, o.side, tick(o.price), o.qty);
        if (!s.rested || s.filled != 0) ++r_.engine_add_errors;
    }

    void add(const Order& o) {
        ++r_.adds;
        if (o.ref == 0 || o.ref >= kTaker || o.qty == 0 || o.price == 0 || !ref_.add(o)) {
            ++r_.bad_adds;
            return;
        }
        if (tick(o.price) < lo_ || tick(o.price) >= hi_) {
            ++r_.adds_outside_band;
            park(o, kOutsideBand);
        } else if (o.price % kTick != 0) {
            ++r_.adds_off_tick;
            park(o, kOffTick);
        } else if (crosses(o)) {
            // The engine would trade this order; the exchange only displayed
            // it. It waits outside until it no longer crosses.
            ++r_.adds_crossed;
            park(o, kCrossedBook);
            held_.push_back(o.ref);
        } else {
            rest(o);
        }
    }

    // Held orders enter in arrival order once they stop crossing. This keeps
    // time priority: anything that arrived later at the same price crossed
    // the same book and is held behind them.
    void release_held() {
        for (std::size_t i = 0; i < held_.size();) {
            const Order* o = parked_.find(held_[i]);
            if (o != nullptr && crosses(*o)) { ++i; continue; }
            if (o != nullptr) {
                const Order in = *o;
                unpark(in, in.qty);
                rest(in);
                ++r_.crossed_released;
            }
            held_.erase(held_.begin() + std::ptrdiff_t(i));
        }
    }

    void unpark(const Order& o, std::uint32_t qty) {
        parked_.reduce(o.ref, qty);
        if (qty == o.qty) why_parked_.erase(o.ref);
    }

    // Removes qty shares of a named order from every book it is in.
    void take_off(const Order& o, std::uint32_t qty) {
        if (parked_.find(o.ref) != nullptr) unpark(o, qty);
        else if (qty == o.qty)              engine_.cancel(o.ref);
        else engine_.modify(o.ref, tick(o.price), o.qty - qty); // keeps its place
        ref_.reduce(o.ref, qty);
    }

    // A cross trade comes after the executions it covers and carries the same
    // timestamp. Non-printable executions wait in pending_ until the next
    // message shows whether they were part of a cross. If not, they are
    // ordinary executions and count in the session they happened in.
    Phase session() const { return trading_ ? session_ : kNotTrading; }
    Tally& tally_for(const Msg& m) {
        const bool waits = m.type == 'C' && !m.printable;
        if (!waits || m.ts != pending_ts_) flush_pending(pending_phase_);
        if (!waits) return r_.phases[session()];
        pending_ts_    = m.ts;
        pending_phase_ = session();
        return pending_;
    }
    void flush_pending(Phase p) {
        r_.phases[p].add(pending_);
        pending_ = Tally{};
    }
    void cross_done(const Msg& m) {
        const Phase cross = m.code == 'O'   ? kOpenCross
                            : m.code == 'C' ? kCloseCross
                            : m.code == 'H' ? kHaltCross
                                            : pending_phase_;
        flush_pending(m.ts == pending_ts_ ? cross : pending_phase_);
    }
    static void count(Tally& t, const Msg& m) {
        ++t.checked;
        t.with_price += m.type == 'C';
        t.non_printable += !m.printable;
        t.at_display += m.type == 'E';
    }

    // The best visible price: its lowest reference and number of orders.
    struct TopLevel { std::uint64_t lowest_ref, orders; };
    TopLevel top_level(lob::Side s) const {
        TopLevel   top{~std::uint64_t{0}, 0};
        const auto best = ref_.best(s);
        ref_.walk(s, [&](const Order& o) {
            if (o.price != best) return false;
            top.lowest_ref = std::min(top.lowest_ref, o.ref);
            ++top.orders;
            return true;
        });
        return top;
    }

    void execute(const Msg& m, const Order& o) {
        Tally& t = tally_for(m);
        count(t, m);
        const TopLevel top    = top_level(o.side);
        const bool     lowest = top.lowest_ref == o.ref;
        if (top.orders == 1) ++t.alone;
        if (m.type == 'E' && lowest) ++t.lowest_ref_first;
        if (m.shares == 0 || m.shares > o.qty) ++r_.bad_share_counts;
        const auto qty = std::uint32_t(std::min<std::uint64_t>(m.shares, o.qty));

        const lob::OrderId front = engine_.front(o.side);
        check_front(o.side, front);

        Reason     why    = kReasons;
        const auto parked = why_parked_.find(o.ref);
        if (parked != why_parked_.end())                  why = parked->second;
        else if (front != o.ref)
            why = engine_best(o.side) != tick(o.price)                 ? kBetterPrice
                  : m.type == 'C' && better(o.side, m.price, o.price) ? kBehindPriced
                  : lowest                                            ? kBehindEarlier
                                                                      : kBehindOther;

        if (why == kReasons && qty != 0) {
            // The engine's choice. Send the other side of the trade.
            auto& fills = engine_.listener().fills;
            fills.clear();
            engine_.submit_limit(kTaker, other(o.side), tick(o.price), qty, lob::Tif::IOC);
            if (fills.size() != 1 || fills[0].maker != o.ref || fills[0].qty != qty ||
                fills[0].px != tick(o.price))
                why = kEngineFill;
            if (parked_better(o)) ++r_.agreed_past_parked;
        }
        if (why == kReasons) {
            ++t.agreed;
            t.with_price_agreed += m.type == 'C';
            t.non_printable_agreed += !m.printable;
            ref_.reduce(o.ref, qty);
            return;
        }
        ++t.reasons[why];
        report(m, o, why, front);
        if (why == kEngineFill) ref_.reduce(o.ref, qty); // the engine already moved
        else                    take_off(o, qty);
    }

    lob::Price engine_best(lob::Side s) const {
        return s == lob::Side::Bid ? engine_.best_bid() : engine_.best_ask();
    }

    static bool better(lob::Side s, std::uint32_t a, std::uint32_t b) {
        return s == lob::Side::Bid ? a > b : a < b;
    }
    bool parked_better(const Order& o) const {
        const std::uint32_t p = parked_.best(o.side);
        return p != 0 && better(o.side, p, o.price);
    }

    // The reference book's own first order, leaving out those the engine was
    // never given, must be the engine's. This separates an engine bug from
    // an exchange that did not follow price-time priority.
    void check_front(lob::Side s, lob::OrderId front) {
        std::uint64_t want = 0;
        ref_.walk(s, [&](const Order& o) {
            if (parked_.find(o.ref) != nullptr) return true;
            want = o.ref;
            return false;
        });
        ++r_.front_checks;
        if (want != front) ++r_.front_mismatches;
    }

    void report(const Msg& m, const Order& o, Reason why, lob::OrderId front) {
        Disagreement d{};
        d.reason     = why;
        d.phase      = session();
        d.type       = m.type;
        d.printable  = m.printable;
        d.ts         = m.ts;
        d.ref        = m.ref;
        d.match      = m.match;
        d.shares     = m.shares;
        d.order      = o;
        d.exec_price = m.type == 'C' ? m.price : o.price;
        d.front_ref  = front;
        if (const Order* f = ref_.find(front)) d.front = *f;
        ref_.walk(o.side, [&](const Order& x) {
            if (x.ref == o.ref) return false;
            ++d.orders_ahead;
            d.shares_ahead += x.qty;
            return true;
        });
        auto& ex = r_.examples[why];
        if (d.phase < kContinuousPhases && d.printable && ex.size() < kExamples) ex.push_back(d);
        if (log_ != nullptr)
            std::fprintf(log_, "%u,%s,%s,%c,%d,%llu,%llu,%llu,%llu,%c,%u,%u,%u,%llu,%llu,%u,%u,%llu,%llu,%llu\n",
                         unsigned(m.locate), kReasonName[why], kPhaseName[d.phase], d.type, int(d.printable),
                         (unsigned long long)d.ts, (unsigned long long)d.match,
                         (unsigned long long)d.ref, (unsigned long long)d.shares,
                         o.side == lob::Side::Bid ? 'B' : 'S', o.price, d.exec_price, o.qty,
                         (unsigned long long)o.ts, (unsigned long long)d.front_ref,
                         d.front.price, d.front.qty, (unsigned long long)d.front.ts,
                         (unsigned long long)d.orders_ahead, (unsigned long long)d.shares_ahead);
    }

    // After every change: let held orders in, then compare best bid, best
    // ask and the touched level against the reference book.
    void settle(lob::Side s, std::uint32_t price) {
        release_held();
        ++r_.top_checks;
        if (!held_.empty()) ++r_.top_checks_while_crossed;
        std::uint64_t level = parked_.qty_at(s, price);
        if (price % kTick == 0) level += engine_.qty_at(s, tick(price));
        if (best(lob::Side::Bid) != ref_.best(lob::Side::Bid) ||
            best(lob::Side::Ask) != ref_.best(lob::Side::Ask) ||
            level != ref_.qty_at(s, price))
            ++r_.top_mismatches;
        if (++changes_ % kFullCheckEvery == 0) full_check();
    }

    // Best price over the engine and the parked orders together.
    std::uint32_t best(lob::Side s) const {
        const auto          e = std::uint32_t(engine_best(s) * kTick);
        const std::uint32_t p = parked_.best(s);
        return e == 0 ? p : p == 0 ? e : better(s, p, e) ? p : e;
    }

    // Order by order: every order the engine should hold, in priority order,
    // with its price and remaining quantity, plus the engine's own audit.
    void full_check() {
        bool ok = engine_.check_invariants() == nullptr &&
                  engine_.resting_orders() + parked_.size() == ref_.size();
        for (const lob::Side s : {lob::Side::Bid, lob::Side::Ask}) {
            std::vector<Order> want;
            ref_.walk(s, [&](const Order& o) {
                if (parked_.find(o.ref) == nullptr) want.push_back(o);
                return true;
            });
            std::size_t i = 0;
            engine_.for_each_order(s, [&](lob::OrderId id, lob::Price px, lob::Qty qty) {
                ok = ok && i < want.size() && want[i].ref == id && tick(want[i].price) == px &&
                     want[i].qty == qty;
                ++i;
            });
            ok = ok && i == want.size();
        }
        ++r_.full_checks;
        if (!ok) ++r_.full_mismatches;
    }

    lob::Price                                lo_, hi_;
    std::FILE*                                log_;
    lob::OrderBookT<FillTape>                 engine_;
    RefBook                                   ref_;    // every visible order
    RefBook                                   parked_; // those not in the engine
    std::unordered_map<std::uint64_t, Reason> why_parked_;
    std::vector<std::uint64_t>                held_; // crossed orders, oldest first
    Tally                                     pending_; // non-printables at pending_ts_
    std::uint64_t                             pending_ts_    = 0;
    Phase                                     pending_phase_ = kPreMarket;
    Results                                   r_;
    std::uint64_t                             changes_ = 0;
    Phase                                     session_ = kPreMarket;
    bool                                      trading_ = false;
};

// ---- whole files ----------------------------------------------------------

struct SymbolRun {
    std::string               symbol;
    std::uint16_t             locate        = 0;
    std::uint32_t             highest_print = 0; // over P, C and Q messages
    std::unique_ptr<Replayer> replayer;
};

struct FileRun {
    std::array<std::uint64_t, 256> messages{}; // by type, whole file
    std::uint64_t                  total = 0, unknown_types = 0;
    std::vector<SymbolRun>         symbols;
    std::string                    error; // empty on success
};

// The band starts at one cent and ends at twice the highest price printed in
// the symbol that day, so it is set by a first pass over the data.
inline lob::Price band_hi(std::uint32_t highest_print) {
    return highest_print == 0 ? lob::Price{1} << 15
                              : lob::Price(2ull * highest_print / kTick) + 1;
}

inline constexpr const char* kLogHeader =
    "locate,reason,phase,type,printable,ts,match,ref,shares,side,price,exec_price,qty_before,added_ts,"
    "front_ref,front_price,front_qty,front_added_ts,orders_ahead,shares_ahead\n";

// Two streaming passes: the first finds each symbol's locate code and
// highest printed price, the second replays.
inline FileRun replay_file(const std::string& path, const std::vector<std::string>& symbols,
                           std::FILE* log = nullptr) {
    FileRun run;
    for (const std::string& s : symbols) run.symbols.push_back({s, 0, 0, nullptr});
    std::vector<int> by_locate(65536, -1);

    auto pass = [&](auto&& f) {
        GzSource         src(path);
        Reader<GzSource> in(src);
        Msg              m;
        while (true) {
            const auto st = in.next(m);
            if (st == Reader<GzSource>::Status::End) return true;
            if (st == Reader<GzSource>::Status::Error) {
                run.error = path + ": " + in.error();
                return false;
            }
            f(m, in.unknown_type());
        }
    };

    if (!pass([&](const Msg& m, bool unknown) {
            if (unknown) return;
            if (m.type == 'R')
                for (std::size_t i = 0; i < run.symbols.size(); ++i)
                    if (run.symbols[i].symbol == m.stock) {
                        run.symbols[i].locate = m.locate;
                        by_locate[m.locate]   = int(i);
                    }
            if (const int i = by_locate[m.locate];
                i >= 0 && (m.type == 'P' || m.type == 'C' || m.type == 'Q'))
                run.symbols[std::size_t(i)].highest_print =
                    std::max(run.symbols[std::size_t(i)].highest_print, m.price);
        }))
        return run;

    for (SymbolRun& s : run.symbols) {
        if (s.locate == 0) {
            run.error = path + ": no stock directory entry for " + s.symbol;
            return run;
        }
        s.replayer = std::make_unique<Replayer>(1, band_hi(s.highest_print), log);
    }

    pass([&](const Msg& m, bool unknown) {
        ++run.total;
        if (unknown) { ++run.unknown_types; return; }
        ++run.messages[std::uint8_t(m.type)];
        if (m.type == 'S')
            for (SymbolRun& s : run.symbols) s.replayer->apply(m);
        else if (const int i = by_locate[m.locate]; i >= 0)
            run.symbols[std::size_t(i)].replayer->apply(m);
    });
    return run;
}

} // namespace itch
