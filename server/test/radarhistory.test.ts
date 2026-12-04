import assert from "node:assert/strict";
import { test } from "node:test";
import { gunzipSync } from "node:zlib";
import {
  packGray4,
  packLayers,
  RADAR_HISTORY_MAX_FRAMES,
  RadarHistory,
  type RadarFrame,
  unpackGray4,
  unpackLayers,
} from "../src/radarhistory.js";

const MIN = 60_000;
const T0 = Date.UTC(2026, 11, 4, 8, 0);
const at = (min: number) => new Date(T0 + min * MIN);

/** A small frame whose packed bytes depend on its time. */
function frame(min: number, size = 8, extra: Partial<RadarFrame> = {}): RadarFrame {
  return { time: at(min), layers: new Uint8Array(size), cloudTime: null, packed: Buffer.alloc(size, min & 255), ...extra };
}
const times = (h: RadarHistory) => h.frames().map((f) => (f.time.getTime() - T0) / MIN);

test("frames stay sorted by time; the same time replaces", () => {
  const h = new RadarHistory({ windowMs: 120 * MIN, maxFrames: 16 });
  assert.equal(h.newest(), undefined);
  for (const m of [20, 0, 10, 30]) h.put(frame(m));
  assert.deepEqual(times(h), [0, 10, 20, 30]);
  h.put(frame(10, 8, { packed: Buffer.alloc(8, 99) }));
  assert.deepEqual(times(h), [0, 10, 20, 30]);
  assert.equal(h.frames()[1]!.packed[0], 99);
  assert.ok(h.has(at(20)));
  assert.ok(!h.has(at(25)));
  assert.equal(h.newest()!.time.getTime(), at(30).getTime());
});

test("pruning is relative to the newest frame, not to now", () => {
  const h = new RadarHistory({ windowMs: 120 * MIN, maxFrames: 16 });
  for (let m = 0; m <= 120; m += 10) h.put(frame(m));
  assert.equal(h.frames().length, 13); // 2 h at 10-min steps: both ends kept
  h.put(frame(130));
  assert.deepEqual(times(h).slice(0, 2), [10, 20]);
  assert.equal(h.frames().length, 13);
  // An old frame beyond the window is dropped at once.
  h.put(frame(5));
  assert.ok(!h.has(at(5)));
  // A long outage (no puts) never empties it: there is no clock.
  assert.equal(h.frames().length, 13);
});

test("maxFrames caps the ring (and never above 16)", () => {
  const h = new RadarHistory({ windowMs: 1000 * MIN, maxFrames: 4 });
  for (let m = 0; m < 10; m++) h.put(frame(m * 10));
  assert.deepEqual(times(h), [60, 70, 80, 90]);
  const big = new RadarHistory({ windowMs: 1000 * MIN, maxFrames: 100 });
  for (let m = 0; m < 30; m++) big.put(frame(m * 10));
  assert.equal(big.frames().length, RADAR_HISTORY_MAX_FRAMES);
});

test("only the newest frame keeps its still", () => {
  const h = new RadarHistory({ windowMs: 120 * MIN, maxFrames: 16 });
  h.put(frame(0, 8, { still: Buffer.alloc(16) }));
  assert.ok(h.newest()!.still);
  h.put(frame(10, 8, { still: Buffer.alloc(16) }));
  assert.equal(h.frames()[0]!.still, undefined);
  assert.ok(h.newest()!.still);
  // backfilling an older frame leaves the newest's still alone
  h.put(frame(5, 8, { still: Buffer.alloc(16) }));
  assert.deepEqual(h.frames().map((f) => f.still !== undefined), [false, false, true]);
});

test("bytes(): 16 full-size frames stay within the memory bound", () => {
  const W = 734;
  const H = 864;
  const MH = H - 130;
  const h = new RadarHistory({ windowMs: 1000 * MIN, maxFrames: 16 });
  for (let m = 0; m < 20; m++) {
    const px = Buffer.alloc(W * H, (m % 16) * 17);
    h.put({ time: at(m * 10), layers: new Uint8Array(W * MH), cloudTime: null, packed: packGray4(px), still: px });
  }
  assert.equal(h.frames().length, 16);
  const ring = 16 * (W * MH + Math.ceil((W * H) / 2)) + W * H;
  assert.equal(h.bytes(), ring);
  assert.ok(h.bytes() <= 15 * 1024 * 1024, `ring ${h.bytes()} bytes`);
  const s = h.strip()!;
  assert.equal(h.bytes(), ring + s.body.length + s.gzip.length);
  assert.ok(h.bytes() <= 22 * 1024 * 1024, `with strip ${h.bytes()} bytes`);
});

test("strip(): undefined below 2 frames; stable hash; changes after a put; gzip round-trips", () => {
  const h = new RadarHistory({ windowMs: 120 * MIN, maxFrames: 16 });
  assert.equal(h.strip(), undefined);
  h.put(frame(0));
  assert.equal(h.strip(), undefined);
  h.put(frame(10));
  const s1 = h.strip()!;
  assert.equal(s1.count, 2);
  assert.deepEqual([...s1.body], [...Buffer.alloc(8, 0), ...Buffer.alloc(8, 10)]); // oldest first
  assert.match(s1.hash, /^[0-9a-f]{16}$/);
  assert.equal(h.strip(), s1); // cached
  assert.deepEqual(gunzipSync(s1.gzip), s1.body);

  const h2 = new RadarHistory({ windowMs: 120 * MIN, maxFrames: 16 });
  h2.put(frame(10));
  h2.put(frame(0));
  assert.equal(h2.strip()!.hash, s1.hash); // same frames, same hash

  h.put(frame(20));
  const s2 = h.strip()!;
  assert.notEqual(s2.hash, s1.hash);
  assert.equal(s2.count, 3);
  // replacing a frame's bytes changes the hash too
  h.replaceAll(h.frames().map((f) => ({ ...f, packed: Buffer.alloc(8, 7) })));
  assert.notEqual(h.strip()!.hash, s2.hash);
  assert.equal(h.strip()!.count, 3);
  h.put(frame(30, 9));
  assert.throws(() => h.strip(), /different sizes/);
  h.clear();
  assert.equal(h.strip(), undefined);
});

test("packGray4 / unpackGray4 round-trip, high nibble first, odd count", () => {
  const px = Buffer.from([0, 255, 17, 34, 136, 68, 255]);
  const p = packGray4(px);
  assert.deepEqual([...p], [0x0f, 0x12, 0x84, 0xf0]);
  assert.deepEqual(unpackGray4(p, px.length), px);
  // non-multiples round to the nearest level
  assert.deepEqual([...packGray4(Buffer.from([8, 9]))], [0x01]);
  const all = Buffer.from(Array.from({ length: 1001 }, (_, i) => (i % 16) * 17));
  assert.deepEqual(unpackGray4(packGray4(all), all.length), all);
  assert.equal(packGray4(all).length, 501);
  assert.throws(() => unpackGray4(Buffer.alloc(2), 5), /fewer than 5/);
});

test("packLayers / unpackLayers", () => {
  const classes = Uint8Array.from([0, 1, 2, 3, 3]);
  const clouds = Uint8Array.from([1, 0, 1, 0, 1]);
  const l = packLayers(classes, clouds, 5);
  assert.deepEqual([...l], [4, 1, 6, 3, 7]);
  assert.deepEqual(unpackLayers(l), { classes, clouds });
  assert.deepEqual([...packLayers(null, null, 3)], [0, 0, 0]);
});
