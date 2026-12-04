import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { loadConfig, type Config } from "../src/config.js";
import { EUMETVIEW_CAPS_URL, type FetchFn } from "../src/mapsources.js";
import { radarLegendHeight } from "../src/radarcompose.js";
import { RADAR_ID, shiftLayer, startRadar } from "../src/radarsource.js";
import { replayFrameBytes } from "../src/server.js";
import { Store, type MapWidget } from "../src/state.js";
import { createGridFeed, GRID_MIN_INTERVAL_MS, STALE_MS, startWeather, weatherPages } from "../src/weathersource.js";

const fixture = (name: string) => readFileSync(new URL(`../fixtures/${name}`, import.meta.url));
const INDEX = JSON.parse(fixture("rainviewer-index.json").toString("utf8")) as {
  host: string;
  radar: { past: { time: number; path: string }[] };
};
const GRID = JSON.parse(fixture("open-meteo-grid.json").toString("utf8")) as { current: Record<string, unknown> }[];

function cfgFor(env: Record<string, string>): Config {
  // a smaller image keeps the tests fast; the logic does not depend on the size
  return loadConfig({ MAP_WIDTH: "300", MAP_HEIGHT: "400", ...env });
}

/**
 * Answers the live sources from the fixtures. `past` is the RainViewer index
 * (editable), `windTurn` rotates every grid wind direction, `down`/`radarDown`
 * make requests fail, `cloudDown` makes GetMap fail for those slot times
 * (ISO); `calls` lists every URL asked for.
 */
function fakeSources() {
  const calls: string[] = [];
  const state = { down: false, radarDown: false, cloudDown: new Set<string>(), past: INDEX.radar.past.map((p) => ({ ...p })), windTurn: 0 };
  const fetch: FetchFn = async (input) => {
    const url = String(input instanceof Request ? input.url : input);
    calls.push(url);
    if (state.down) throw new Error("network down");
    if (state.radarDown && url.includes("rainviewer.com")) return new Response("down", { status: 503 });
    const json = (v: unknown) => new Response(JSON.stringify(v), { headers: { "content-type": "application/json" } });
    const png = (b: Buffer) => new Response(new Uint8Array(b), { headers: { "content-type": "image/png" } });
    if (url.startsWith("https://api.open-meteo.com/")) {
      return json(GRID.map((loc) => ({
        ...loc,
        current: { ...loc.current, wind_direction_10m: ((loc.current.wind_direction_10m as number) + state.windTurn) % 360 },
      })));
    }
    if (url === "https://api.rainviewer.com/public/weather-maps.json") return json({ ...INDEX, radar: { past: state.past, nowcast: [] } });
    const tile = /^https:\/\/tilecache\.rainviewer\.com\/.*\/512\/7\/(\d+)\/(\d+)\/2\/0_1\.png$/.exec(url);
    if (tile) return png(fixture(`radar-7-${tile[1]}-${tile[2]}.png`));
    if (url === EUMETVIEW_CAPS_URL) {
      return new Response(new Uint8Array(fixture("eumetview-clm-capabilities.xml")), { headers: { "content-type": "text/xml" } });
    }
    if (url.startsWith("https://view.eumetsat.int/geoserver/wms?") && url.includes("request=GetMap")) {
      if (state.cloudDown.has(new URL(url).searchParams.get("time") ?? "")) return new Response("down", { status: 503 });
      return png(fixture("clouds-clm.png"));
    }
    throw new Error(`unexpected fetch: ${url}`);
  };
  return { fetch, calls, state };
}

function clock(start = Date.UTC(2026, 11, 4, 9, 40)) {
  let t = start;
  return { now: () => new Date(t), advance: (ms: number) => (t += ms) };
}

const isTile = (u: string) => u.startsWith("https://tilecache.");
const isIndex = (u: string) => u.startsWith("https://api.rainviewer.com/");
const isGrid = (u: string) => u.startsWith("https://api.open-meteo.com/") && !u.includes("hourly=");
const isGetMap = (u: string) => u.includes("request=GetMap");

function setup(env: Record<string, string> = {}, prep?: (s: ReturnType<typeof fakeSources>) => void) {
  const cfg = cfgFor({ WEATHER_SOURCE: "live", ...env });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  prep?.(src);
  const c = clock();
  const logs: string[] = [];
  const deps = { fetch: src.fetch, now: c.now, log: (m: string) => logs.push(m) };
  const grid = createGridFeed(cfg, deps);
  const rs = startRadar(store, cfg, { ...deps, grid });
  const radar = () => store.getWidget(RADAR_ID) as MapWidget;
  const strip = () => {
    const s = rs.replay();
    assert.ok(s !== "off");
    return s;
  };
  return { cfg, store, src, c, logs, rs, grid, radar, strip };
}

test("live: the first poll fetches the index, all frames' tiles, the grid and the cloud slots", async (t) => {
  const s = setup();
  t.after(s.rs.stop);
  assert.equal(s.radar().status, "unknown");
  await s.rs.ready;
  const calls = s.src.calls;
  assert.equal(calls.filter(isIndex).length, 1);
  assert.equal(calls.filter(isTile).length, 4 * 4);
  assert.equal(calls.filter(isGrid).length, 1);
  assert.equal(calls.filter((u) => u === EUMETVIEW_CAPS_URL).length, 1);
  // frames 08:50, 09:00, 09:10, 09:20 UTC -> slots 08:45, 09:00, 09:15
  assert.deepEqual(calls.filter(isGetMap).map((u) => new URL(u).searchParams.get("time")).sort(), [
    "2026-12-04T08:45:00.000Z",
    "2026-12-04T09:00:00.000Z",
    "2026-12-04T09:15:00.000Z",
  ]);
  const w = s.radar();
  assert.deepEqual(s.store.getState().pages.find((p) => p.id === "radar")?.widgets.map((x) => x.id), [RADAR_ID]);
  assert.equal(w.type, "map");
  assert.equal(w.status, "ok", w.detail);
  assert.equal(w.width, 300);
  assert.equal(w.height, 400);
  assert.equal(w.replayFrameMs, 1000);
  assert.equal(w.replayHoldMs, 2000);
  const img = s.rs.image();
  assert.ok(img && img !== "off");
  assert.equal(img.pixels.length, 300 * 400);
  assert.equal(w.src, `/api/radar.gray?v=${img.hash}`);
  const strip = s.strip();
  assert.ok(strip);
  assert.equal(strip.count, 4);
  assert.equal(strip.body.length, 4 * replayFrameBytes(300, 400));
  assert.equal(strip.width, 300);
  assert.equal(strip.height, 400);
  assert.equal(w.replaySrc, `/api/radar/replay.gray?v=${strip.hash}`);
});

test("live: a poll with the same index fetches only the index and the capabilities and changes nothing", async (t) => {
  const s = setup();
  t.after(s.rs.stop);
  await s.rs.ready;
  const v = s.store.getVersion();
  const { src, replaySrc } = s.radar();
  const before = s.src.calls.length;
  s.c.advance(60 * 1000);
  await s.rs.poll();
  assert.deepEqual(s.src.calls.slice(before), ["https://api.rainviewer.com/public/weather-maps.json", EUMETVIEW_CAPS_URL]);
  assert.equal(s.radar().src, src);
  assert.equal(s.radar().replaySrc, replaySrc);
  assert.equal(s.store.getVersion(), v);
});

test("live: cloud slots are fetched newest first; a failing slot is logged and skipped, then retried", async (t) => {
  const s = setup({}, (src) => src.state.cloudDown.add("2026-12-04T08:45:00.000Z"));
  t.after(s.rs.stop);
  await s.rs.ready;
  const slotsOf = (calls: string[]) => calls.filter(isGetMap).map((u) => new URL(u).searchParams.get("time"));
  assert.deepEqual(slotsOf(s.src.calls), ["2026-12-04T09:15:00.000Z", "2026-12-04T09:00:00.000Z", "2026-12-04T08:45:00.000Z"]);
  assert.ok(s.logs.some((l) => l.startsWith("radar: clouds 2026-12-04T08:45:00.000Z failed:")), s.logs.join("\n"));
  assert.ok(!s.logs.some((l) => l.startsWith("radar: clouds failed")), s.logs.join("\n"));
  assert.equal(s.radar().status, "ok", s.radar().detail);
  const { src, replaySrc } = s.radar();
  // next poll: only the missing slot is asked for again; once held, its frame is repacked (replay changes, still not)
  s.src.state.cloudDown.clear();
  const before = s.src.calls.length;
  s.c.advance(60 * 1000);
  await s.rs.poll();
  assert.deepEqual(slotsOf(s.src.calls.slice(before)), ["2026-12-04T08:45:00.000Z"]);
  assert.equal(s.radar().src, src);
  assert.notEqual(s.radar().replaySrc, replaySrc);
});

test("live: when every missing cloud slot fails the clouds layer fails, the radar still builds", async (t) => {
  const s = setup({}, (src) => {
    for (const t of ["08:45", "09:00", "09:15"]) src.state.cloudDown.add(`2026-12-04T${t}:00.000Z`);
  });
  t.after(s.rs.stop);
  await s.rs.ready;
  assert.equal(s.src.calls.filter(isGetMap).length, 3);
  assert.ok(s.logs.some((l) => l.startsWith("radar: clouds failed")), s.logs.join("\n"));
  assert.equal(s.strip()?.count, 4);
});

test("live: a new frame in the index fetches exactly 4 tiles and changes src and replaySrc", async (t) => {
  const s = setup();
  t.after(s.rs.stop);
  await s.rs.ready;
  const { src, replaySrc } = s.radar();
  s.src.state.past.push({ time: 1796376600, path: "/v2/radar/synthetic005" });
  const before = s.src.calls.length;
  s.c.advance(10 * 60 * 1000);
  await s.rs.poll();
  const calls = s.src.calls.slice(before);
  assert.equal(calls.filter(isTile).length, 4);
  assert.ok(calls.filter(isTile).every((u) => u.includes("/synthetic005/")));
  assert.equal(calls.filter(isGetMap).length, 0); // its slot (capped at 09:15) is held
  assert.equal(s.strip()?.count, 5);
  assert.notEqual(s.radar().src, src);
  assert.notEqual(s.radar().replaySrc, replaySrc);
  assert.equal(s.radar().status, "ok");
});

test("live: frames older than RADAR_HISTORY_MIN are not fetched", async (t) => {
  const s = setup({ RADAR_HISTORY_MIN: "20" });
  t.after(s.rs.stop);
  await s.rs.ready;
  const tiles = s.src.calls.filter(isTile);
  assert.equal(tiles.length, 3 * 4);
  assert.ok(!tiles.some((u) => u.includes("/synthetic001/")));
  assert.equal(s.strip()?.count, 3);
});

test("live: replaySrc is absent with 1 frame and present with 2", async (t) => {
  const s = setup({}, (src) => {
    src.state.past = src.state.past.slice(-1);
  });
  t.after(s.rs.stop);
  await s.rs.ready;
  assert.equal(s.radar().status, "ok");
  assert.ok(s.radar().src);
  assert.equal(s.radar().replaySrc, undefined);
  assert.equal(s.strip(), undefined);
  s.src.state.past.push({ time: 1796376600, path: "/v2/radar/synthetic005" });
  s.c.advance(10 * 60 * 1000);
  await s.rs.poll();
  assert.match(s.radar().replaySrc ?? "", /^\/api\/radar\/replay\.gray\?v=[0-9a-f]{16}$/);
  assert.equal(s.strip()?.count, 2);
});

test("live: a wind change changes both src and replaySrc", async (t) => {
  const s = setup();
  t.after(s.rs.stop);
  await s.rs.ready;
  const { src, replaySrc } = s.radar();
  s.src.state.windTurn = 90;
  s.c.advance(GRID_MIN_INTERVAL_MS - 60 * 1000);
  await s.rs.poll(); // grid not due yet
  assert.equal(s.radar().src, src);
  s.c.advance(60 * 1000);
  await s.rs.poll();
  assert.equal(s.src.calls.filter(isGrid).length, 2);
  assert.notEqual(s.radar().src, src);
  assert.notEqual(s.radar().replaySrc, replaySrc);
  assert.equal(s.src.calls.filter(isTile).length, 16); // no tile again
});

test("live: MAP_CLOUDS=grid makes no EUMETView request", async (t) => {
  const s = setup({ MAP_CLOUDS: "grid" });
  t.after(s.rs.stop);
  await s.rs.ready;
  assert.equal(s.src.calls.filter((u) => u.includes("eumetsat")).length, 0);
  assert.equal(s.radar().status, "ok");
  assert.equal(s.strip()?.count, 4);
});

test("live: status unknown -> ok -> warn while the radar fails -> error after 60 minutes of no data", async (t) => {
  const s = setup();
  t.after(s.rs.stop);
  assert.equal(s.radar().status, "unknown");
  await s.rs.ready;
  assert.equal(s.radar().status, "ok");
  const { src, replaySrc } = s.radar();
  s.src.state.radarDown = true;
  s.c.advance(60 * 1000);
  await s.rs.poll();
  assert.equal(s.radar().status, "warn");
  assert.match(s.radar().detail ?? "", /^radar failed, data from \d\d:\d\d$/);
  assert.equal(s.radar().src, src); // last good frames kept
  assert.equal(s.radar().replaySrc, replaySrc);
  s.src.state.down = true;
  s.c.advance(STALE_MS);
  await s.rs.poll();
  assert.equal(s.radar().status, "error");
  assert.equal(s.radar().src, src);
});

test("live: the grid is fetched once for the map and the radar within 15 minutes", async (t) => {
  const cfg = cfgFor({ WEATHER_SOURCE: "live" });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  const c = clock();
  const deps = { fetch: src.fetch, now: c.now };
  const ws = startWeather(store, cfg, deps);
  const rs = startRadar(store, cfg, { ...deps, grid: ws.grid });
  t.after(() => {
    ws.stop();
    rs.stop();
  });
  await Promise.all([ws.ready, rs.ready]);
  assert.equal(src.calls.filter(isGrid).length, 1);
  for (let k = 0; k < 14; k++) {
    c.advance(60 * 1000);
    await ws.refreshMap();
    await rs.poll();
  }
  assert.equal(src.calls.filter(isGrid).length, 1);
  c.advance(60 * 1000);
  await Promise.all([ws.refreshMap(), rs.poll()]);
  assert.equal(src.calls.filter(isGrid).length, 2);
  assert.equal((store.getWidget("map") as MapWidget).status, "ok");
  assert.equal((store.getWidget(RADAR_ID) as MapWidget).status, "ok");
});

test("fixture mode: complete at ready with 4 moving frames, no fetch, deterministic", async () => {
  const hashes: string[] = [];
  for (let run = 0; run < 2; run++) {
    const cfg = cfgFor({ WEATHER_SOURCE: "fixture" });
    const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
    const grid = createGridFeed(cfg, { fetch: async () => assert.fail("no fetch") });
    const rs = startRadar(store, cfg, { grid, fetch: async () => assert.fail("no fetch") });
    await rs.ready;
    const w = store.getWidget(RADAR_ID) as MapWidget;
    assert.equal(w.status, "ok");
    assert.equal(w.detail, "fixture data");
    const img = rs.image();
    assert.ok(img && img !== "off");
    const strip = rs.replay();
    assert.ok(strip && strip !== "off");
    assert.equal(strip.count, 4);
    assert.equal(w.src, `/api/radar.gray?v=${img.hash}`);
    assert.equal(w.replaySrc, `/api/radar/replay.gray?v=${strip.hash}`);
    // the frames differ (the precipitation moves)
    const fb = replayFrameBytes(300, 400);
    const frames = [0, 1, 2, 3].map((k) => strip.body.subarray(k * fb, (k + 1) * fb).toString("hex"));
    assert.equal(new Set(frames).size, 4);
    hashes.push(`${img.hash}/${strip.hash}`);
  }
  assert.equal(hashes[0], hashes[1]);
});

test("off mode: image and replay are off, no widget", async () => {
  const cfg = cfgFor({ WEATHER_SOURCE: "off" });
  const store = new Store({ title: "T", initialVersion: 1 });
  const grid = createGridFeed(cfg);
  const rs = startRadar(store, cfg, { grid, fetch: async () => assert.fail("no fetch") });
  await rs.ready;
  rs.stop();
  assert.equal(rs.image(), "off");
  assert.equal(rs.replay(), "off");
  assert.equal(store.hasWidget(RADAR_ID), false);
});

test("RADAR_CREDITS adds the credits row: the legend grows from 102 to 130 px, the image size stays", async (t) => {
  assert.deepEqual([radarLegendHeight(), radarLegendHeight(false), radarLegendHeight(true)], [102, 102, 130]);
  const off = setup({ WEATHER_SOURCE: "fixture" });
  const on = setup({ WEATHER_SOURCE: "fixture", RADAR_CREDITS: "1" });
  t.after(off.rs.stop);
  t.after(on.rs.stop);
  await Promise.all([off.rs.ready, on.rs.ready]);
  assert.deepEqual([on.radar().width, on.radar().height], [off.radar().width, off.radar().height]);
  assert.notEqual(on.radar().src, off.radar().src);
});

test("shiftLayer moves pixels and clears what is uncovered", () => {
  const src = Uint8Array.from([1, 2, 3, 4, 5, 6]); // 3 x 2
  assert.deepEqual([...shiftLayer(src, 3, 2, 1, 0)], [0, 1, 2, 0, 4, 5]);
  assert.deepEqual([...shiftLayer(src, 3, 2, 0, -1)], [4, 5, 6, 0, 0, 0]);
});
