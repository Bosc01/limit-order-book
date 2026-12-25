import { BUY, SELL, load } from "./engine.js";

const $ = (id) => document.getElementById(id);
const money = (ticks) => (ticks / 100).toFixed(2);
const count = (n) => n.toLocaleString("en-US");
const shares = (n) => `${count(n)} ${n === 1 ? "share" : "shares"}`;
const ROWS = 8;
const BENCH = 1_000_000;
const HINT = "To read what each order does, press Next order or pick the slowest speed.";

let engine;
let playing = !matchMedia("(prefers-reduced-motion: reduce)").matches;
let owed = 0; // made-up orders that are due but not sent yet
let before = 0; // time of the last frame
let seen = 0; // trades already handled
let tape = [];
const own = new Map(); // the visitor's orders, by id

function cell(row, text) {
  row.insertCell().textContent = text;
}

/** One sentence about the last order, for reading step by step. */
function describe(r) {
  const side = r.side === BUY ? "buy" : "sell";
  const traded = r.filled ? `${shares(r.filled)} traded right away` : "nothing traded";
  switch (r.kind) {
    case "limit":
      if (!r.ok) return `Order to ${side} ${r.qty} at ${money(r.price)}, all or nothing. There was not enough to trade with, so it was dropped.`;
      if (r.rested && !r.filled) return `New order to ${side} ${r.qty} at ${money(r.price)}. Nobody is on the other side yet, so it joins the back of the queue.`;
      return `New order to ${side} ${r.qty} at ${money(r.price)}. ${traded[0].toUpperCase()}${traded.slice(1)}${r.rested ? `, and ${r.qty - r.filled} joined the queue` : ""}.`;
    case "market":
      return `Order to ${side} ${r.qty} at any price. ${traded[0].toUpperCase()}${traded.slice(1)}.`;
    case "cancel":
      return r.ok ? `Order ${r.id} was cancelled and left the queue.` : `Cancel for order ${r.id} did nothing, because the order is no longer in the book.`;
    default:
      if (!r.ok) return `Change to order ${r.id} did nothing, because the order is no longer in the book.`;
      return `Order ${r.id} changed to ${r.qty} at ${money(r.price)}${r.filled ? `, and ${shares(r.filled)} traded` : ""}.`;
  }
}

function drawSide(body, levels, most, side) {
  const mine = new Set([...own.values()].filter((o) => o.side === side && o.left).map((o) => o.price));
  const rows = Array.from({ length: ROWS }, (_, i) => levels[i]);
  if (side === SELL) rows.reverse(); // the best sell price sits next to the middle
  body.replaceChildren(
    ...rows.map((level) => {
      const row = document.createElement("tr");
      if (!level) {
        cell(row, "\u00a0"), cell(row, ""), cell(row, "");
        return row;
      }
      row.style.setProperty("--size", `${(100 * level.qty) / most}%`);
      row.classList.toggle("has-mine", mine.has(level.price));
      cell(row, money(level.price)), cell(row, count(level.qty)), cell(row, count(level.orders));
      return row;
    })
  );
}

function drawOwn() {
  if (!own.size) {
    const empty = document.createElement("li");
    empty.className = "empty";
    empty.textContent = "None yet. Place one below the best sell price to see it wait.";
    $("own").replaceChildren(empty);
    return;
  }
  // Keep the elements, so a Cancel button does not vanish under a click.
  $("own").querySelector(".empty")?.remove();
  for (const order of own.values()) {
    if (!order.item) {
      order.item = document.createElement("li");
      order.text = document.createElement("span");
      order.button = document.createElement("button");
      order.button.type = "button";
      order.button.textContent = "Cancel";
      order.button.addEventListener("click", () => {
        if (engine.cancel(order.id)) order.cancelled = true;
        draw();
      });
      order.item.append(order.text, order.button);
      $("own").prepend(order.item);
    }
    const name = `${order.side === BUY ? "Buy" : "Sell"} ${count(order.qty)} ${order.price ? `at ${money(order.price)}` : "at market"}`;
    const filled = order.filled ? `${count(order.filled)} traded at an average of ${(order.spent / order.filled / 100).toFixed(2)}. ` : "";
    let state = "";
    if (order.cancelled) state = "Cancelled.";
    else if (order.left) state = order.ahead ? `${shares(order.ahead)} ahead of you at this price.` : "You are first in line at this price.";
    else if (order.filled === order.qty) state = "Done.";
    else state = "Nobody was left to trade with.";
    order.text.textContent = `${name}. ${filled}${state}`;
    order.button.hidden = order.cancelled || !order.left;
  }
}

/** Read what changed in the engine and show it. */
function draw() {
  const total = engine.tradeCount();
  tape = [...engine.trades(Math.max(seen, total - 12)).reverse(), ...tape].slice(0, 12);
  seen = total;
  for (const order of own.values()) {
    if (order.cancelled || !order.left) continue;
    Object.assign(order, engine.queue(order.side, order.id));
  }

  const { bids, asks } = engine.depth();
  const most = Math.max(1, ...bids.map((l) => l.qty), ...asks.map((l) => l.qty));
  drawSide($("asks"), asks, most, SELL);
  drawSide($("bids"), bids, most, BUY);
  $("spread").textContent = bids[0] && asks[0]
    ? `Gap ${money(asks[0].price - bids[0].price)}. ${count(engine.resting())} orders waiting.`
    : "One side is empty.";

  $("trades").replaceChildren(
    ...tape.map((t) => {
      const row = document.createElement("tr");
      row.className = t.side === BUY ? "buy" : "sell";
      row.classList.toggle("has-mine", own.has(t.taker) || own.has(t.maker));
      cell(row, money(t.price)), cell(row, count(t.qty)), cell(row, t.side === BUY ? "Buyer" : "Seller");
      return row;
    })
  );
  drawOwn();
}

/** Credit the visitor's orders for every trade since number `from`. */
function settle(from) {
  for (const t of engine.trades(from)) {
    for (const order of [own.get(t.maker), own.get(t.taker)]) {
      if (!order) continue;
      order.filled += t.qty;
      order.spent += t.qty * t.price;
    }
  }
}

function advance(n) {
  let last;
  const waiting = [...own.values()].some((o) => o.left && !o.cancelled);
  while (n > 0) {
    // With an order in the book, go one at a time so that no trade is missed.
    const some = waiting ? 1 : Math.min(n, 5000);
    const from = engine.tradeCount();
    last = engine.step(some);
    if (waiting) settle(from);
    n -= some;
  }
  return last;
}

function frame(now) {
  if (playing) {
    owed += (Math.min(now - before, 100) / 1000) * Number($("speed").value);
    const n = Math.floor(owed);
    if (n) {
      owed -= n;
      const last = advance(n);
      draw();
      $("story").textContent = Number($("speed").value) <= 3 ? describe(last) : HINT;
    }
  }
  before = now;
  requestAnimationFrame(frame);
}

function setPlaying(value) {
  playing = value;
  $("play").textContent = value ? "Pause" : "Play";
}

function place(side, price, qty) {
  const from = engine.tradeCount();
  const r = engine.place(side, price, qty);
  own.set(r.id, { id: r.id, side, price, qty, filled: 0, spent: 0, left: r.rested ? 1 : 0, ahead: 0, cancelled: false });
  settle(from);
  draw();
  $("story").textContent = `You: ${describe(r)}`;
}

$("play").addEventListener("click", () => setPlaying(!playing));
$("next").addEventListener("click", () => {
  setPlaying(false);
  const last = advance(1);
  draw();
  $("story").textContent = describe(last);
});

$("order").addEventListener("submit", (event) => {
  event.preventDefault();
  const side = Number(new FormData(event.target).get("side"));
  const qty = $("qty").valueAsNumber;
  const market = event.submitter?.value === "market";
  if (!Number.isInteger(qty) || qty < 1 || qty > 9999) return $("qty").focus();
  place(side, market ? 0 : Math.round($("price").valueAsNumber * 100), qty);
});

// Suggest a price that waits in the book, not one that trades at once.
function suggest() {
  const { bids, asks } = engine.depth();
  const side = Number(document.querySelector("[name=side]:checked").value);
  const best = side === BUY ? bids[0] : asks[0];
  if (best) $("price").value = money(best.price);
}
document.querySelectorAll("[name=side]").forEach((input) => input.addEventListener("change", suggest));

$("run").addEventListener("click", async () => {
  $("run").disabled = true;
  $("speed-result").textContent = "Running.";
  const was = playing;
  setPlaying(false);
  await new Promise((done) => setTimeout(done, 50)); // let the page show the message first
  const times = Array.from({ length: 5 }, () => engine.speed(BENCH)).sort((a, b) => a - b);
  $("speed-result").textContent =
    `${(BENCH / times[2] / 1000).toFixed(1)} million a second on this device, in the browser. ` +
    "The normal build measured 68.9 million a second on an Apple M5, with a different method, so do not compare them directly.";
  setPlaying(was);
  $("run").disabled = false;
});

try {
  const response = await fetch("engine.wasm");
  if (!response.ok) throw new Error(`HTTP ${response.status}`);
  engine = await load(await response.arrayBuffer());
  engine.reset(Math.floor(Math.random() * 1e9));
  engine.step(400); // start with a full book
  seen = Math.max(0, engine.tradeCount() - 12);
  draw();
  suggest();
  $("story").textContent = HINT;
  setPlaying(playing);
  requestAnimationFrame((now) => {
    before = now;
    frame(now);
  });
} catch (error) {
  $("problem").hidden = false;
  $("problem").textContent = `The engine did not load (${error.message}). Reload the page, or try a newer browser.`;
}
