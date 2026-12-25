// Loads engine.wasm and turns its memory into plain objects.
const KIND = ["limit", "market", "cancel", "modify"];
const KEPT = 10_000;
export const BUY = 0;
export const SELL = 1;

export async function load(bytes) {
  // The C library asks for a file API that this program never uses.
  const unused = new Proxy({}, { get: () => () => 0 });
  const { instance } = await WebAssembly.instantiate(bytes, { wasi_snapshot_preview1: unused });
  const wasm = instance.exports;
  wasm._initialize();
  // Memory can grow, so make a new view for every read.
  const ints = (pointer, count) => new Int32Array(wasm.memory.buffer, pointer, count);

  const result = (pointer) => {
    const [kind, side, id, price, qty, filled, rested, ok] = ints(pointer, 8);
    return { kind: KIND[kind], side, id, price, qty, filled, rested: !!rested, ok: !!ok };
  };

  return {
    reset: (seed) => wasm.reset(seed),
    step: (n) => result(wasm.step(n)),
    place: (side, price, qty) => result(wasm.place(side, price, qty)),
    cancel: (id) => !!wasm.cancel(id),
    queue(side, id) {
      const [left, ahead] = ints(wasm.queue(side, id), 2);
      return { left, ahead };
    },
    depth() {
      const cells = ints(wasm.depth(), 48);
      const side = (start) =>
        Array.from({ length: 8 }, (_, i) => {
          const [price, qty, orders] = cells.subarray(start + i * 3);
          return { price, qty, orders };
        }).filter((row) => row.price);
      return { bids: side(0), asks: side(24) };
    },
    tradeCount: () => wasm.trade_count(),
    // Trades after number `since`, oldest first. The engine keeps the last 10,000.
    trades(since) {
      const total = wasm.trade_count();
      const cells = ints(wasm.tape_ptr(), 5 * KEPT);
      const list = [];
      for (let n = Math.max(since, total - KEPT); n < total; n++) {
        const [taker, maker, price, qty, side] = cells.subarray((n % KEPT) * 5);
        list.push({ n, taker, maker, price, qty, side });
      }
      return list;
    },
    resting: () => wasm.resting(),
    sound: () => !!wasm.sound(),
    check: (seed, n) => wasm.check(seed, n),
    speed(n) {
      wasm.bench_prepare(n);
      const start = performance.now();
      wasm.bench_run();
      return performance.now() - start;
    },
  };
}
