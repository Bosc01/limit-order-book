// node demo/test.mjs [native check program]
// The browser build must match the native build trade for trade.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { BUY, SELL, load } from "./engine.js";

const engine = await load(readFileSync(new URL("engine.wasm", import.meta.url)));

if (process.argv[2]) {
  for (const seed of [1, 7, 42]) {
    const native = Number(execFileSync(process.argv[2], [seed, 1_000_000]));
    assert.ok(native > 0, "the native book is damaged");
    assert.equal(engine.check(seed, 1_000_000), native, `seed ${seed}`);
    console.log(`seed ${seed}: same trades and same final book, 1,000,000 orders`);
  }
}

// The oldest order at a price trades first, and the page sees the queue.
engine.reset(1);
const first = engine.place(SELL, 10_000, 30);
const second = engine.place(SELL, 10_000, 50);
assert.deepEqual(engine.queue(SELL, second.id), { left: 50, ahead: 30 });
const buy = engine.place(BUY, 10_000, 40);
assert.equal(buy.filled, 40);
assert.deepEqual(engine.trades(0).map((t) => [t.maker, t.qty]), [[first.id, 30], [second.id, 10]]);
assert.deepEqual(engine.queue(SELL, second.id), { left: 40, ahead: 0 });
assert.deepEqual(engine.depth(), { bids: [], asks: [{ price: 10_000, qty: 40, orders: 1 }] });
assert.equal(engine.cancel(second.id), true);
assert.equal(engine.cancel(second.id), false);
assert.equal(engine.resting(), 0);

// A long session with a visitor's orders in it.
engine.reset(42);
for (let i = 0; i < 200; i++) {
  engine.step(500);
  const { bids, asks } = engine.depth();
  assert.ok(bids[0].price < asks[0].price, "the book is crossed");
  engine.place(i % 2, i % 3 ? bids[0].price : 0, 25);
}
assert.ok(engine.sound());
assert.equal(engine.trades(0).length, Math.min(engine.tradeCount(), 10_000));

// The largest order a visitor can send never loses a trade.
engine.reset(3);
for (let i = 0; i < 9_999; i++) engine.place(SELL, 10_000, 1);
engine.place(BUY, 10_000, 9_999);
assert.equal(engine.trades(0).length, 9_999);
assert.ok(engine.speed(100_000) > 0);
console.log("page functions work");
