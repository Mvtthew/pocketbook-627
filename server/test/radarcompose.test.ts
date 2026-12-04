import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { HEAVY, NONE, RAIN, SNOW, syntheticLayers } from "../src/mapcompose.js";
import { fitBbox, toPx } from "../src/mapgeo.js";
import { parseGrid } from "../src/mapsources.js";
import { chain, DEFAULT_PRECIP_TYPE, gridSnowFallback, radarSnowColours, type PrecipTypeSource } from "../src/precip.js";
import {
  composeRadar,
  RADAR_LEGEND_HEIGHT,
  RADAR_LEVEL,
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
const H = 864;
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

test("rain and heavy rain are solid fills at their levels; snow has black stars; clouds and clear sky", async () => {
  // no wind, no outline, no cities: only the layers in the map area
  const img = await composeRadar(input({ windSvg: "", outline: [], cities: [] }));
  const count = (cls: number, cloud: number) => {
    const seen = new Map<number, number>();
    for (let i = 0; i < W * MH; i++) {
      if (LAYERS.radar[i] !== cls || LAYERS.clouds[i] !== cloud) continue;
      if (Math.floor(i / W) < 50) continue; // title
      seen.set(img.pixels[i]!, (seen.get(img.pixels[i]!) ?? 0) + 1);
    }
    return seen;
  };
  const rain = count(RAIN, 1);
  assert.ok(rain.size > 0);
  assert.deepEqual([...count(RAIN, 0).keys(), ...rain.keys()].filter((v) => v !== RADAR_LEVEL.rain * 17), []);
  assert.deepEqual([...count(HEAVY, 1).keys(), ...count(HEAVY, 0).keys()], [RADAR_LEVEL.heavy * 17]);
  const snow = new Map([...count(SNOW, 1), ...count(SNOW, 0)]);
  assert.ok((snow.get(0) ?? 0) > 100, "snow stars");
  assert.ok([...snow.keys()].every((v) => v === 0 || v === RADAR_LEVEL.cloud * 17 || v === RADAR_LEVEL.clear * 17));
  assert.deepEqual([...count(NONE, 1).keys()], [RADAR_LEVEL.cloud * 17]);
  assert.deepEqual([...count(NONE, 0).keys()], [RADAR_LEVEL.clear * 17]);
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
