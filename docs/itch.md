# Replaying a NASDAQ day

`itch_replay` feeds one day of NASDAQ TotalView-ITCH 5.0 to the final engine,
one engine per symbol, and asks a question at every visible execution: is
the resting order that NASDAQ named the one this engine would trade next?
Every table on this page and in the README section comes from
`results/itch/`, one JSON file per symbol, through `scripts/results.py`.

<!-- BEGIN generated: itch-source -->
File `12302019.NASDAQ_ITCH50.gz`, MD5 `23514ef98821448a3f8f4c5b4095f3f5` (published checksum not available), 268,744,780 messages, replayed at commit `7ec799d`.
<!-- END generated -->

NASDAQ lists an `.md5sum` file next to this one, but in December 2026 the
server answered 404 for it. The gzip checksum is correct and the size is the
one NASDAQ lists.

The symbols, in `itch/symbols.txt`, were committed before any market data
was read.

## Method

Each message is applied to the engine and to a separate reference book
(`std::map` of `std::list`) that is built only from the feed.

| message | action |
|---|---|
| A, F | add at the back of the queue |
| X | reduce the order, which keeps its place |
| D | remove the order |
| U | remove the old order, add the new one at the back |
| E, C | the test below, then reduce the named order |
| P, Q, B | counted; they do not change the visible book |

For an E or C message:

1. Ask the engine which order is first at the best price on that side.
2. If it is the named order, send an IOC from the other side at that price for
   the executed size. The engine must report exactly one fill, against that
   order, for that size. This counts as an agreement.
3. If it is not, count a disagreement and its reason, and reduce the named
   order directly, so that one disagreement does not cause the next.

### Which executions count

* Cross: a C message marked non-printable that carries the same nanosecond
  timestamp as the cross trade (Q) message that follows it. The Q message
  says which cross: opening, closing, or halt.
* Not trading: any other execution while the last trading action (H) message
  for the stock says halted, paused, or quoting only.
* Continuous trading: everything else. This is the main number. It covers
  pre-market, regular, and after-hours trading, split by the system events
  for the start and end of market hours.

The first replay used a simpler rule that left every non-printable execution
out of the main number. In these files many of them match no cross, so they
now count, which lowers the agreement. The last column shows them.

<!-- BEGIN generated: itch-phases -->
| symbol | pre market | regular hours | after hours | opening cross | closing cross | halt cross | not trading | continuous, non-printable |
|---|---|---|---|---|---|---|---|---|
| AAPL | 357 of 357 | 59,313 of 60,072 | 92 of 92 | 3 of 3 | 19 of 19 | 0 of 0 | 0 of 0 | 5 of 12 |
| MSFT | 231 of 231 | 33,439 of 35,028 | 46 of 46 | 0 of 0 | 10 of 10 | 0 of 0 | 0 of 0 | 7 of 35 |
| AMD | 276 of 276 | 36,200 of 37,438 | 74 of 74 | 1 of 1 | 0 of 0 | 0 of 0 | 0 of 0 | 3 of 43 |
| INTC | 23 of 23 | 18,843 of 19,364 | 9 of 9 | 0 of 0 | 9 of 9 | 0 of 0 | 0 of 0 | 0 of 154 |
| CSCO | 34 of 34 | 11,500 of 11,936 | 17 of 17 | 0 of 0 | 9 of 9 | 0 of 0 | 0 of 0 | 0 of 48 |
| all | 921 of 921 | 159,295 of 163,838 | 238 of 238 | 4 of 4 | 47 of 47 | 0 of 0 | 0 of 0 | 15 of 292 |
<!-- END generated -->

Each cell is agreements of executions checked. No stock here was halted.

### Orders the engine cannot hold

The band runs from one cent to twice the highest price printed in the symbol
that day, found by a first pass over the file. Orders outside it, and
orders not priced on a whole cent, are kept beside the engine. If one of them
trades, that is a disagreement. None did.

An order that would match on arrival is also kept beside the engine, because
the exchange displayed it without a match. It enters when it no longer
crosses, in arrival order, so it keeps its time priority. This happened zero
times in the five symbols. The synthetic tests cover it.

### Book comparisons

After every change the best bid, the best ask, and the total at the price
that changed are compared with the reference book. The first order in the
queue is compared at every execution. Every 1000 changes, and at the end, the
two books are compared order by order, with queue position, price, and size.

<!-- BEGIN generated: itch-books -->
| symbol | band, dollars | orders added | outside the band | not on a cent | crossing on arrival | best prices and level | first in queue | whole book | mismatches |
|---|---|---|---|---|---|---|---|---|---|
| AAPL | 0.01 to 585.36 | 795,712 | 45 | 3 | 0 | 1,609,147 | 60,543 | 1,610 | 0 |
| MSFT | 0.01 to 318.30 | 630,899 | 27 | 2 | 0 | 1,270,785 | 35,315 | 1,271 | 0 |
| AMD | 0.01 to 92.52 | 733,505 | 85 | 0 | 0 | 1,553,308 | 37,789 | 1,554 | 0 |
| INTC | 0.01 to 120.04 | 391,814 | 25 | 0 | 0 | 789,640 | 19,405 | 790 | 0 |
| CSCO | 0.01 to 95.78 | 284,929 | 25 | 0 | 0 | 576,101 | 11,996 | 577 | 0 |
<!-- END generated -->

## Why the exchange chose another order

No execution passed over a better price. Every disagreement is about position
in the queue at the best price, and has one of two causes. Neither is a fault
in the engine: it ranks orders by the time they arrive, and the feed does not
give the time or the price that NASDAQ ranked them by.

**Received earlier than displayed.** The specification says a reference number
is assigned when an order is received. Some orders appear in the feed at the
opening cross, or in the seconds after it, with a reference far lower than
those already on the book. By the specification they were received earlier,
and the feed displayed them later. The replay queues them when they appear.
NASDAQ traded them first.

This can be tested on every execution at the displayed price (E messages):
did NASDAQ trade the lowest reference at the best price?

<!-- BEGIN generated: itch-receipt -->
| symbol | executions at the displayed price | named the lowest reference | share | all executions with one visible order at the best price |
|---|---|---|---|---|
| AAPL | 60,203 | 60,203 | 100.000% | 33,302 of 60,521 |
| MSFT | 34,739 | 34,739 | 100.000% | 12,928 of 35,305 |
| AMD | 36,922 | 36,922 | 100.000% | 10,012 of 37,788 |
| INTC | 18,892 | 18,892 | 100.000% | 3,837 of 19,396 |
| CSCO | 11,643 | 11,643 | 100.000% | 2,163 of 11,987 |
| all | 162,399 | 162,399 | 100.000% | 62,242 of 164,997 |
<!-- END generated -->

The last column gives the weak part of the test: with one visible order at
the best price, time priority has nothing to decide.

**Traded at a better price than displayed.** A C message gives an execution
price that differs from the displayed price. In these cases the named order
bought above its displayed price, or sold below it, so it was worth more to
the other side than the orders ahead of it. This fits an order type such as
NASDAQ's price to comply order, which is displayed one increment away from
the price it is ranked at. The feed does not name the order type.

The first example of each kind in each symbol, with times in Eastern Time:

<!-- BEGIN generated: itch-examples -->
| symbol | executed | order | displayed | side, displayed price | traded at | order ahead of it | displayed | opening cross |
|---|---|---|---|---|---|---|---|---|
| AAPL | 09:30:12.330179669 | 3559857 | 09:30:02.846219230 | buy 289.29 | 289.2900 | 7813621 | 09:29:58.885215282 | 09:30:00.776180089 |
| MSFT | 09:30:01.499296817 | 43707 | 09:30:00.829393767 | sell 159.00 | 159.0000 | 845595 | 05:23:16.954934262 | 09:30:00.829393767 |
| AMD | 09:30:00.993486781 | 4635957 | 09:30:00.568279236 | sell 46.17 | 46.1700 | 6924965 | 09:26:21.240007008 | 09:30:00.568279236 |
| INTC | 09:30:46.439877781 | 1984746 | 09:30:02.404158842 | buy 59.85 | 59.8500 | 2560318 | 08:18:46.892486065 | 09:30:00.654462364 |
| CSCO | 09:35:12.524293907 | 2779409 | 09:30:00.322457467 | buy 47.70 | 47.7000 | 5523165 | 08:59:01.558637135 | 09:30:00.322457467 |
| AAPL | 09:41:56.712301841 | 21429301 | 09:41:56.711824353 | sell 287.51 | 287.5000 | 21429269 | 09:41:56.711723033 | 09:30:00.776180089 |
| MSFT | 09:30:31.337005642 | 8992819 | 09:30:31.336914312 | buy 158.86 | 158.8700 | 7681571 | 09:30:00.434591316 | 09:30:00.829393767 |
| AMD | 09:30:11.560374721 | 8941537 | 09:30:11.556896746 | sell 46.12 | 46.1100 | 8941493 | 09:30:11.556702185 | 09:30:00.568279236 |
| INTC | 09:30:22.658804166 | 6903962 | 09:30:22.658773023 | buy 59.92 | 59.9300 | 37854 | 09:30:00.654462364 | 09:30:00.654462364 |
| CSCO | 09:31:06.301533536 | 9922541 | 09:31:06.300530850 | buy 47.83 | 47.8400 | 9922521 | 09:31:06.300477771 | 09:30:00.322457467 |
<!-- END generated -->

The replay does not correct for either cause. An engine fed by reference
number would agree more often, but that rule was found in this same data, so
the main number stays as the engine produced it.

## Limits

* One day, 30 December 2019, and five large, liquid NASDAQ stocks.
* Visible orders only. Hidden orders appear only as P messages, after they
  trade, so nothing here tests their priority.
* The feed reports the result of matching. It does not show the incoming
  order, so the replay tests which resting order is chosen and not how an
  order is swept across several levels.
* The feed carried no halts in these symbols, so the halt rules are tested on
  synthetic data only.

## Running it

```bash
# the file is about 3.5 GB and stays outside the repository
scripts/itch_replay.sh /path/to/12302019.NASDAQ_ITCH50.gz
python3 scripts/results.py readme
```

Sources: [message format](https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf),
[file framing](https://nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf),
[sample files](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH).
