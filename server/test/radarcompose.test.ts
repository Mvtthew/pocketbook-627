import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { HEAVY, LEVEL, NONE, patternInk, precipGray, RAIN, SNOW, SWATCH, syntheticLayers } from "../src/mapcompose.js";
import { fitBbox, toPx } from "../src/mapgeo.js";
import { parseGrid } from "../src/mapsources.js";
import { chain, DEFAULT_PRECIP_TYPE, gridSnowFallback, radarSnowColours, type PrecipTypeSource } from "../src/precip.js";
import {
  composeRadar,
  PRECIP_HALO,
  precipHalo,
  RADAR_LEGEND_HEIGHT,
  radarLegendHeight,
  radarRegions,
  type RadarComposeInput,
  type Rect,
  replayHint,
  replayOffset,
} from "../src/radarcompose.js";
import { packGray4, unpackGray4 } from "../src/radarhistory.js";
import { streamlines, windField, windSummary, windSvg } from "../src/wind.js";

const BBOX = [21.1, 49.0, 23.6, 50.8] as const;
const W = 734;
const H = 952;
const MH = H - RADAR_LEGEND_HEIGHT;
const FITTED = fitBbox(BBOX, W, MH);
const GRID = parseGrid(JSON.parse(readFileSync(new URL("../fixtures/open-meteo-grid.json", import.meta.url), "utf8")), BBOX);
const LAYERS = syntheticLayers(FITTED, W, MH);
const WIND_SVG = windSvg(streamlines(windField(GRID.data, FITTED, W, MH), W, MH));
const NEWEST = new Date("2026-12-04T09:20:00Z");

const input = (over: Partial<RadarComposeInput> = {}): RadarComposeInput => ({
  width: W,
  height: H,
  fitted: FITTED,
  classes: LAYERS.radar,
  clouds: LAYERS.clouds,
  windSvg: WIND_SVG,
  windSummary: windSummary(GRID.data),
  times: { radar: NEWEST, clouds: LAYERS.times.clouds, wind: GRID.time },
  hasReplay: true,
  ...over,
});

const inside = (r: Rect, x: number, y: number) => x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;

/** The bounding box of the pixels that differ. */
function diffBox(a: Buffer, b: Buffer, w: number): Rect | null {
  let x0 = Infinity, y0 = Infinity, x1 = -1, y1 = -1;
  for (let i = 0; i < a.length; i++) {
    if (a[i] === b[i]) continue;
    const x = i % w, y = Math.floor(i / w);
    x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y);
  }
  return x1 < 0 ? null : { x: x0, y: y0, w: x1 - x0 + 1, h: y1 - y0 + 1 };
}

test("still: size, only multiples of 17, deterministic hash; gray4 round-trips it exactly", async () => {
  const a = await composeRadar(input());
  assert.deepEqual([a.width, a.height, a.pixels.length], [W, H, W * H]);
  for (const v of a.pixels) assert.equal(v % 17, 0);
  assert.match(a.hash, /^[0-9a-f]{16}$/);
  const b = await composeRadar(input());
  assert.equal(b.hash, a.hash);
  assert.deepEqual(unpackGray4(packGray4(a.pixels), a.pixels.length), a.pixels);
});

const HALO = precipHalo(LAYERS.radar, W, MH);

test("clouds, rain, heavy rain and snow use the map page's grays and patterns, anchored to the image; white edge around precipitation", async () => {
  // no wind, no outline, no cities: only the layers in the map area
  const img = await composeRadar(input({ windSvg: "", outline: [], cities: [] }));
  const seen = new Set<number>();
  let edge = 0;
  for (let i = 50 * W; i < W * MH; i++) { // below the title
    const x = i % W, y = Math.floor(i / W);
    if (inside(radarRegions(W, H, 4).hint, x, y)) continue;
    const cls = LAYERS.radar[i]!, cloud = !!LAYERS.clouds[i];
    if (HALO[i]) {
      assert.equal(img.pixels[i], 255, `edge at ${x},${y}`);
      edge++;
      continue;
    }
    assert.equal(img.pixels[i], precipGray(cls, cloud, x, y), `class ${cls} cloud ${cloud} at ${x},${y}`);
    seen.add(cls * 2 + (cloud ? 1 : 0));
  }
  for (const cls of [NONE, RAIN, HEAVY, SNOW]) assert.ok(seen.has(cls * 2) || seen.has(cls * 2 + 1), `class ${cls} present`);
  assert.ok(edge > 1000, `${edge} edge pixels`);
  // the classes are told apart by pattern: rain "/" lines, heavy crosshatch, snow stars
  assert.ok(patternInk(RAIN, 0, 0) && !patternInk(RAIN, 3, 3) && patternInk(HEAVY, 3, 3));
});

test("precipHalo: a ring of about PRECIP_HALO px around precipitation, never on it; empty without precipitation", () => {
  const w = 41, h = 41, c = 20 * w + 20;
  const one = new Uint8Array(w * h);
  assert.equal(precipHalo(one, w, h).some((v) => v !== 0), false);
  one[c] = RAIN;
  const ring = precipHalo(one, w, h);
  assert.equal(ring[c], 0);
  const r = PRECIP_HALO;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const d = Math.hypot(x - 20, y - 20);
      if (d === 0) continue;
      if (d <= r) assert.equal(ring[y * w + x], 1, `inside ${x},${y}`);
      if (d > r + 1) assert.equal(ring[y * w + x], 0, `outside ${x},${y}`);
    }
  }
  assert.equal(ring[20 * w + 20 + r], 1);
  assert.equal(ring[20 * w + 20 + r + 1], 0);
  // at the image border too, and r = 0 is no edge
  const corner = new Uint8Array(w * h);
  corner[0] = SNOW;
  assert.equal(precipHalo(corner, w, h)[1], 1);
  assert.equal(precipHalo(corner, w, h, 0).some((v) => v !== 0), false);
});

test("precipitation and its white edge cover the wind; elsewhere the wind is drawn", async () => {
  const bare = { outline: [], cities: [] };
  const withWind = await composeRadar(input(bare));
  const noWind = await composeRadar(input({ ...bare, windSvg: "" }));
  let covered = 0, outside = 0;
  for (let i = 0; i < W * MH; i++) {
    if (withWind.pixels[i] === noWind.pixels[i]) continue;
    const x = i % W, y = Math.floor(i / W);
    assert.ok(LAYERS.radar[i] === NONE && !HALO[i], `wind shows at ${x},${y} (class ${LAYERS.radar[i]}, edge ${HALO[i]})`);
    outside++;
  }
  for (let i = 0; i < W * MH; i++) if (LAYERS.radar[i] !== NONE || HALO[i]) covered++;
  assert.ok(covered > 10000 && outside > 5000, `${covered} ${outside}`);
});

test("legend swatches are the map page's swatches", async () => {
  const img = await composeRadar(input());
  const step = (W - 24) / 4;
  [[NONE, true], [RAIN, false], [HEAVY, false], [SNOW, false]].forEach(([cls, cloud], k) => {
    const sx = Math.round(12 + k * step), sy = MH + SWATCH.top;
    for (let y = sy + 1; y < sy + SWATCH.h - 1; y++)
      for (let x = sx + 1; x < sx + SWATCH.w - 1; x++)
        assert.equal(img.pixels[y * W + x], precipGray(cls as number, cloud as boolean, x - sx, y - sy), `swatch ${k} at ${x},${y}`);
    assert.equal(img.pixels[sy * W + sx], LEVEL.ink * 17);
  });
});

test("no title; the credits row only with credits (and then a shorter map area)", async () => {
  const blank = { classes: null, clouds: null, windSvg: "", outline: [], cities: [] };
  const img = await composeRadar(input(blank));
  for (let y = 0; y < 50; y++) for (let x = 0; x < 300; x++) assert.equal(img.pixels[y * W + x], 255, `title area ${x},${y}`);
  const ink = (p: Buffer, y0: number, y1: number) => p.subarray(y0 * W, y1 * W).some((v) => v === 0);
  assert.ok(!ink(img.pixels, H - 8, H), "no credits");
  const MHC = H - radarLegendHeight(true);
  const withCredits = await composeRadar(input({ ...blank, credits: true, fitted: fitBbox(BBOX, W, MHC) }));
  assert.ok(ink(withCredits.pixels, H - 28, H), "credits row");
  // the legend strip's top rule moves up by the credits row
  assert.equal(img.pixels[MH * W + 5], 0);
  assert.equal(withCredits.pixels[MHC * W + 5], 0);
  assert.equal(withCredits.pixels[(MHC - 1) * W + 5], 255);
  assert.equal(radarRegions(W, H, 4, true).dots.y, radarRegions(W, H, 4).dots.y - 28);
});

test("the still and a replay frame differ only in the label box, the dot row and the hint", async () => {
  const still = await composeRadar(input());
  const rp = await composeRadar(input({ replay: { index: 3, count: 4, newest: NEWEST } }));
  assert.notEqual(rp.hash, still.hash);
  const reg = radarRegions(W, H, 4);
  let label = 0, dots = 0, hint = 0;
  for (let i = 0; i < still.pixels.length; i++) {
    if (still.pixels[i] === rp.pixels[i]) continue;
    const x = i % W, y = Math.floor(i / W);
    if (inside(reg.label, x, y)) label++;
    else if (inside(reg.dots, x, y)) dots++;
    else if (inside(reg.hint, x, y)) hint++;
    else assert.fail(`pixel (${x}, ${y}) differs outside the replay regions`);
  }
  assert.ok(label > 0 && dots > 0 && hint > 0, `${label} ${dots} ${hint}`);
});

test("the still shows the Tap hint only when a replay exists", async () => {
  const withHint = await composeRadar(input());
  const without = await composeRadar(input({ hasReplay: false }));
  const def = await composeRadar(input({ hasReplay: undefined }));
  assert.equal(def.hash, without.hash); // default: no hint
  const reg = radarRegions(W, H, 4);
  let hint = 0;
  for (let i = 0; i < without.pixels.length; i++) {
    if (without.pixels[i] === withHint.pixels[i]) continue;
    const x = i % W, y = Math.floor(i / W);
    assert.ok(inside(reg.hint, x, y), `pixel (${x}, ${y}) differs outside the hint`);
    hint++;
  }
  assert.ok(hint > 0);
  // without a replay the hint area is as blank as on a replay frame
  const rp = await composeRadar(input({ replay: { index: 3, count: 4, newest: NEWEST } }));
  for (let y = reg.hint.y; y < reg.hint.y + reg.hint.h; y++)
    for (let x = reg.hint.x; x < reg.hint.x + reg.hint.w; x++)
      assert.equal(without.pixels[y * W + x], rp.pixels[y * W + x], `hint area ${x},${y}`);
});

test("two replay frames with the same layers differ only in label and dots", async () => {
  const at = (index: number, min: number) =>
    composeRadar(input({ times: { radar: new Date(NEWEST.getTime() - min * 60000), clouds: null, wind: null }, replay: { index, count: 13, newest: NEWEST } }));
  const a = await at(0, 30);
  const b = await at(12, 30); // same time label: only the dots differ
  const box = diffBox(a.pixels, b.pixels, W)!;
  const reg = radarRegions(W, H, 13);
  assert.ok(inside(reg.dots, box.x, box.y) && inside(reg.dots, box.x + box.w - 1, box.y + box.h - 1), JSON.stringify(box));
  // different times change the label (and the times row of the legend, which names the frame's radar time)
  const c = await at(0, 110);
  for (let i = 0; i < a.pixels.length; i++) {
    if (a.pixels[i] === c.pixels[i]) continue;
    const x = i % W, y = Math.floor(i / W);
    assert.ok(inside(reg.label, x, y) || y >= MH, `(${x}, ${y})`);
  }
  assert.notEqual(c.hash, a.hash);
});

test("wind present vs no wind changes the map area only", async () => {
  const a = await composeRadar(input());
  const b = await composeRadar(input({ windSvg: "" }));
  const box = diffBox(a.pixels, b.pixels, W)!;
  assert.ok(box && box.y + box.h <= MH, "wind is clipped to the map area");
  let n = 0;
  for (let i = 0; i < a.pixels.length; i++) if (a.pixels[i] !== b.pixels[i]) n++;
  assert.ok(n > 5000, `${n} pixels`);
});

test("cities and the legend are drawn; wrong layer size throws; null layers give a clear map", async () => {
  const img = await composeRadar(input({ classes: null, clouds: null, windSvg: "", windSummary: "" }));
  const [rx, ry] = toPx(22.0, 50.04, FITTED, W, MH).map(Math.round) as [number, number]; // Rzeszów dot
  assert.equal(img.pixels[ry * W + rx], 0);
  assert.equal(img.pixels[(MH + 1) * W + 300], 0); // legend rule
  await assert.rejects(composeRadar(input({ classes: new Uint8Array(10) })), /classes layer has 10 pixels/);
  await assert.rejects(composeRadar(input({ clouds: new Uint8Array(10) })), /clouds layer has 10 pixels/);
});

test("replayOffset and replayHint", () => {
  const m = (min: number) => new Date(NEWEST.getTime() - min * 60000);
  assert.equal(replayOffset(m(0), NEWEST), "now");
  assert.equal(replayOffset(m(10), NEWEST), "-0:10");
  assert.equal(replayOffset(m(110), NEWEST), "-1:50");
  assert.equal(replayOffset(m(120), NEWEST), "-2:00");
  assert.equal(replayHint(120), "Tap: last 2 h");
  assert.equal(replayHint(90), "Tap: last 90 min");
});

test("precip chain: radar snow colours is identity; the grid fallback works on a copy", () => {
  const ctx = { time: NEWEST, grid: GRID.data, fitted: FITTED, w: W, h: MH };
  const classes = Uint8Array.from(LAYERS.radar);
  assert.equal(radarSnowColours.refine(classes, ctx), classes);
  assert.equal(gridSnowFallback.refine(classes, { ...ctx, grid: null }), classes);
  const out = DEFAULT_PRECIP_TYPE.refine(classes, ctx);
  assert.deepEqual(classes, LAYERS.radar); // input untouched
  assert.equal(out.length, classes.length);
  assert.equal(DEFAULT_PRECIP_TYPE.name, "radar-snow-colours+grid-snow-fallback");
  // a chain runs its sources in order
  const order: string[] = [];
  const tag = (name: string, v: number): PrecipTypeSource => ({ name, refine: (c) => { order.push(name); return c.map(() => v); } });
  assert.deepEqual([...chain(tag("a", 1), tag("b", 2)).refine(new Uint8Array(2), ctx)], [2, 2]);
  assert.deepEqual(order, ["a", "b"]);
});
