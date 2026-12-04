import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { loadConfig } from "../src/config.js";
import { EUMETVIEW_CAPS_URL, type FetchFn } from "../src/mapsources.js";
import { Store, type MapWidget, type WeatherWidget } from "../src/state.js";
import {
  createGridFeed,
  GRID_MIN_INTERVAL_MS,
  MAP_ID,
  startWeather,
  STALE_MS,
  WEATHER_ID,
  weatherPages,
  type WeatherConfig,
} from "../src/weathersource.js";

const fixture = (name: string) => readFileSync(new URL(`../fixtures/${name}`, import.meta.url));

function cfgFor(env: Record<string, string>): WeatherConfig {
  // a smaller map keeps the tests fast; the logic does not depend on the size
  return loadConfig({ MAP_WIDTH: "300", MAP_HEIGHT: "400", ...env });
}

/**
 * Answers the live sources from the fixtures. `down` makes every request fail,
 * `radarDown`/`cloudsDown`/`capsDown` only those of one source (`capsDown`:
 * the EUMETView GetCapabilities); `calls` lists every URL asked for.
 */
function fakeSources() {
  const calls: string[] = [];
  const state = { down: false, radarDown: false, cloudsDown: false, capsDown: false };
  const fetch: FetchFn = async (input) => {
    const url = String(input instanceof Request ? input.url : input);
    calls.push(url);
    if (state.down) throw new Error("network down");
    if (state.radarDown && url.includes("rainviewer.com")) return new Response("down", { status: 503 });
    if (state.capsDown && url === EUMETVIEW_CAPS_URL) return new Response("down", { status: 503 });
    if (state.cloudsDown && url.startsWith("https://view.eumetsat.int/")) return new Response("down", { status: 503 });
    const json = (b: Buffer) => new Response(new Uint8Array(b), { headers: { "content-type": "application/json" } });
    const png = (b: Buffer) => new Response(new Uint8Array(b), { headers: { "content-type": "image/png" } });
    if (url.startsWith("https://api.open-meteo.com/") && url.includes("hourly=")) return json(fixture("open-meteo-forecast.json"));
    if (url.startsWith("https://api.open-meteo.com/")) return json(fixture("open-meteo-grid.json"));
    if (url === "https://api.rainviewer.com/public/weather-maps.json") return json(fixture("rainviewer-index.json"));
    const tile = /^https:\/\/tilecache\.rainviewer\.com\/.*\/512\/7\/(\d+)\/(\d+)\/2\/0_1\.png$/.exec(url);
    if (tile) return png(fixture(`radar-7-${tile[1]}-${tile[2]}.png`));
    if (url === EUMETVIEW_CAPS_URL) {
      return new Response(new Uint8Array(fixture("eumetview-clm-capabilities.xml")), { headers: { "content-type": "text/xml" } });
    }
    if (url.startsWith("https://view.eumetsat.int/geoserver/wms?") && url.includes("request=GetMap")) return png(fixture("clouds-clm.png"));
    throw new Error(`unexpected fetch: ${url}`);
  };
  return { fetch, calls, state };
}

function clock(start = Date.UTC(2026, 11, 4, 9, 40)) {
  let t = start;
  return { now: () => new Date(t), advance: (ms: number) => (t += ms) };
}

function setup(env: Record<string, string> = {}) {
  const cfg = cfgFor({ WEATHER_SOURCE: "live", ...env });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  const c = clock();
  const logs: string[] = [];
  const ws = startWeather(store, cfg, { fetch: src.fetch, now: c.now, log: (m) => logs.push(m) });
  const weather = () => store.getWidget(WEATHER_ID) as WeatherWidget;
  const map = () => store.getWidget(MAP_ID) as MapWidget;
  return { cfg, store, src, c, logs, ws, weather, map };
}

test("live: a good first refresh gives ok weather and an ok map with src = hash", async (t) => {
  const s = setup();
  t.after(s.ws.stop);
  await s.ws.ready;
  const w = s.weather();
  assert.equal(w.type, "weather");
  assert.equal(w.status, "ok");
  assert.equal(w.title, "Rzeszów, Podkarpackie");
  assert.match(w.detail ?? "", /^Open-Meteo\.com · \d\d:\d\d$/);
  assert.equal(w.series[0]!.values.length, 9);
  const m = s.map();
  assert.equal(m.status, "ok");
  assert.equal(m.width, 300);
  assert.equal(m.height, 400);
  const img = s.ws.mapImage();
  assert.ok(img && img !== "off");
  assert.equal(img.pixels.length, 300 * 400);
  assert.equal(m.src, `/api/map.gray?v=${img.hash}`);
  // 1 forecast + radar index + 4 tiles + 1 grid + clouds capabilities + GetMap; nothing retried
  assert.equal(s.src.calls.length, 9);
  // the clouds are asked for at the slot time from the capabilities
  const getMap = new URL(s.src.calls.find((u) => u.includes("request=GetMap"))!);
  assert.equal(getMap.searchParams.get("time"), "2026-12-04T09:15:00.000Z");
  assert.equal(s.src.calls.filter((u) => u.startsWith("https://tilecache.")).length, 4);
  assert.ok(s.logs.some((l) => /^map: \d+ snow pixels$/.test(l)), s.logs.join("\n"));
});

test("live: the same input again does not change the state, also later", async (t) => {
  const s = setup();
  t.after(s.ws.stop);
  await s.ws.ready;
  const v = s.store.getVersion();
  const src = s.map().src;
  await s.ws.refreshMap();
  await s.ws.refreshWeather();
  assert.equal(s.store.getVersion(), v);
  // Later, with the same satellite slot (and the grid fetched again): same image, same src.
  s.c.advance(GRID_MIN_INTERVAL_MS + 60 * 1000);
  const before = s.src.calls.length;
  await s.ws.refreshMap();
  assert.equal(s.src.calls.slice(before).filter((u) => u.startsWith("https://api.open-meteo.com/")).length, 1);
  assert.equal(s.map().src, src);
  assert.equal(s.map().status, "ok");
  assert.equal(s.store.getVersion(), v);
});

test("live: the grid is fetched at most every 900 s whatever MAP_REFRESH_SEC is", async (t) => {
  const s = setup({ MAP_REFRESH_SEC: "60" });
  t.after(s.ws.stop);
  await s.ws.ready;
  const gridCalls = () => s.src.calls.filter((u) => u.startsWith("https://api.open-meteo.com/") && !u.includes("hourly=")).length;
  assert.equal(gridCalls(), 1);
  for (let k = 1; k < 15; k++) {
    s.c.advance(60 * 1000);
    await s.ws.refreshMap();
  }
  assert.equal(gridCalls(), 1); // 14 minutes
  s.c.advance(60 * 1000);
  await s.ws.refreshMap();
  assert.equal(gridCalls(), 2); // 15 minutes
  assert.equal(s.map().status, "ok");
});

test("live: EUMETView down from the start while radar works gives warn, not unknown", async (t) => {
  const cfg = cfgFor({ WEATHER_SOURCE: "live" });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  src.state.cloudsDown = true;
  const c = clock();
  const ws = startWeather(store, cfg, { fetch: src.fetch, now: c.now });
  t.after(ws.stop);
  await ws.ready;
  const map = () => store.getWidget(MAP_ID) as MapWidget;
  assert.equal(map().status, "warn");
  assert.equal(map().detail, "clouds failed");
  assert.ok(map().src);
  // radar keeps refreshing: still warn while the clouds have been failing for less than 60 minutes
  for (let k = 0; k < 5; k++) {
    c.advance(10 * 60 * 1000);
    await ws.refreshMap();
    assert.equal(map().status, "warn", `after ${(k + 1) * 10} min`);
  }
  // the cloud layer has had no data for 60 minutes, but radar still refreshes: warn, not error
  c.advance(10 * 60 * 1000);
  await ws.refreshMap();
  assert.equal(map().status, "warn");
  assert.ok(map().src);
  src.state.cloudsDown = false;
  c.advance(10 * 60 * 1000);
  await ws.refreshMap();
  assert.equal(map().status, "ok");
  assert.equal(map().detail, undefined);
});

test("live: layers failing in turn stay warn, never error", async (t) => {
  const s = setup();
  t.after(s.ws.stop);
  await s.ws.ready;
  // radar fails, then clouds, then radar ... each layer is at most 10 minutes without good data
  for (let k = 0; k < 14; k++) {
    s.src.state.radarDown = k % 2 === 0;
    s.src.state.cloudsDown = k % 2 === 1;
    s.c.advance(10 * 60 * 1000);
    await s.ws.refreshMap();
    assert.equal(s.map().status, "warn", `step ${k}`);
    assert.match(s.map().detail ?? "", k % 2 === 0 ? /^radar failed, data from / : /^clouds failed, data from /);
  }
  s.src.state.radarDown = false;
  s.src.state.cloudsDown = false;
  s.c.advance(10 * 60 * 1000);
  await s.ws.refreshMap();
  assert.equal(s.map().status, "ok");
});

test("live: without the capabilities the clouds get the fetch time and the map is warn", async (t) => {
  const cfg = cfgFor({ WEATHER_SOURCE: "live" });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  src.state.capsDown = true;
  const c = clock();
  const logs: string[] = [];
  const ws = startWeather(store, cfg, { fetch: src.fetch, now: c.now, log: (m) => logs.push(m) });
  t.after(ws.stop);
  await ws.ready;
  const m = store.getWidget(MAP_ID) as MapWidget;
  assert.equal(m.status, "warn");
  assert.match(m.detail ?? "", /^clouds time unknown \(HTTP 503 from view\.eumetsat\.int\)$/);
  assert.ok(m.src);
  const getMap = new URL(src.calls.find((u) => u.includes("request=GetMap"))!);
  assert.equal(getMap.searchParams.get("time"), null);
  assert.ok(logs.some((l) => l.startsWith("map: clouds time unknown")), logs.join("\n"));
  src.state.capsDown = false;
  c.advance(10 * 60 * 1000);
  await ws.refreshMap();
  assert.equal(store.getWidget(MAP_ID)!.status, "ok");
});

test("live: a later failure keeps the values and src, status warn; after 60 minutes error", async (t) => {
  const s = setup();
  t.after(s.ws.stop);
  await s.ws.ready;
  const src = s.map().src;
  const value = s.weather().value;
  s.src.state.down = true;
  s.c.advance(10 * 60 * 1000);
  await s.ws.refreshWeather();
  await s.ws.refreshMap();
  assert.equal(s.weather().status, "warn");
  assert.equal(s.weather().value, value);
  // the clock started at 09:40Z = 10:40 in Warsaw
  assert.equal(s.weather().detail, "Open-Meteo failed, data from 10:40");
  assert.equal(s.map().status, "warn");
  assert.equal(s.map().src, src);
  // the grid is not asked again within 900 s, so it is not failing yet
  assert.equal(s.map().detail, "radar, clouds failed, data from 10:40");
  const img = s.ws.mapImage();
  assert.ok(img && img !== "off" && src === `/api/map.gray?v=${img.hash}`);

  s.c.advance(STALE_MS - 10 * 60 * 1000 - 1); // 59:59.999 after the last good data
  await s.ws.refreshWeather();
  await s.ws.refreshMap();
  assert.equal(s.weather().status, "warn");
  assert.equal(s.map().status, "warn");
  s.c.advance(1);
  await s.ws.refreshWeather();
  await s.ws.refreshMap();
  assert.equal(s.weather().status, "error");
  assert.equal(s.weather().value, value);
  assert.equal(s.map().status, "error");
  assert.equal(s.map().src, src);

  // recovery (after 900 s, when the grid is asked again)
  s.src.state.down = false;
  s.c.advance(GRID_MIN_INTERVAL_MS);
  await s.ws.refreshWeather();
  await s.ws.refreshMap();
  assert.equal(s.weather().status, "ok");
  assert.equal(s.map().status, "ok");
});

test("live: no data at all stays unknown, then error after 60 minutes", async (t) => {
  const cfg = cfgFor({ WEATHER_SOURCE: "live" });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  src.state.down = true;
  const c = clock();
  const ws = startWeather(store, cfg, { fetch: src.fetch, now: c.now });
  t.after(ws.stop);
  await ws.ready;
  assert.equal(store.getWidget(WEATHER_ID)!.status, "unknown");
  assert.equal(store.getWidget(MAP_ID)!.status, "unknown");
  assert.equal(ws.mapImage(), undefined);
  assert.equal((store.getWidget(MAP_ID) as MapWidget).src, undefined);
  c.advance(STALE_MS);
  await ws.refreshWeather();
  await ws.refreshMap();
  assert.equal(store.getWidget(WEATHER_ID)!.status, "error");
  assert.equal(store.getWidget(MAP_ID)!.status, "error");
});

test("live: MAP_CLOUDS=grid and off make no EUMETView request", async () => {
  for (const mode of ["grid", "off"]) {
    const s = setup({ MAP_CLOUDS: mode });
    await s.ws.ready;
    s.ws.stop();
    assert.equal(s.src.calls.filter((u) => u.includes("eumetsat")).length, 0, mode);
    assert.equal(s.map().status, "ok", mode);
    assert.ok(s.map().src, mode);
  }
});

test("fixture mode: zero fetch calls, ready gives complete widgets, deterministic", async () => {
  const hashes: string[] = [];
  for (let k = 0; k < 2; k++) {
    const cfg = loadConfig({ WEATHER_SOURCE: "fixture" });
    const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
    let calls = 0;
    const fetch: FetchFn = async () => {
      calls++;
      throw new Error("no fetch in fixture mode");
    };
    const ws = startWeather(store, cfg, { fetch });
    await ws.ready;
    ws.stop();
    assert.equal(calls, 0);
    const w = store.getWidget(WEATHER_ID) as WeatherWidget;
    assert.equal(w.status, "ok");
    assert.equal(w.value, "0.8");
    assert.equal(w.now, 4);
    const m = store.getWidget(MAP_ID) as MapWidget;
    assert.equal(m.status, "ok");
    assert.equal(m.width, 734);
    assert.equal(m.height, 864);
    const img = ws.mapImage();
    assert.ok(img && img !== "off");
    assert.equal(img.pixels.length, 734 * 864);
    assert.equal(m.src, `/api/map.gray?v=${img.hash}`);
    hashes.push(img.hash);
    assert.deepEqual(
      store.getState().pages.map((p) => [p.id, p.title, p.cols, p.rows, p.widgets.map((x) => x.id)]),
      [
        ["weather", "Weather", 1, 1, ["weather"]],
        ["map", "Weather map", 1, 1, ["map"]],
        ["radar", "Radar", 1, 1, []], // the radar widget comes from radarsource.ts
      ],
    );
  }
  assert.equal(hashes[0], hashes[1]);
});

test("off mode: no pages, no widgets, mapImage is off", async () => {
  const cfg = loadConfig({ WEATHER_SOURCE: "off" });
  assert.deepEqual(weatherPages(cfg), []);
  const store = new Store({ title: "T", initialVersion: 1 });
  const ws = startWeather(store, cfg, { fetch: async () => assert.fail("no fetch") });
  await ws.ready;
  ws.stop();
  assert.equal(ws.mapImage(), "off");
  assert.equal(store.hasWidget(WEATHER_ID), false);
  assert.equal(store.hasWidget(MAP_ID), false);
  assert.equal(store.getVersion(), 1);
});

test("live: the map uses the shared grid feed and does not fetch the grid again within 15 minutes", async (t) => {
  const cfg = cfgFor({ WEATHER_SOURCE: "live" });
  const store = new Store({ title: "T", initialVersion: 1, pages: weatherPages(cfg) });
  const src = fakeSources();
  const c = clock();
  const grid = createGridFeed(cfg, { fetch: src.fetch, now: c.now });
  await grid.refresh(); // e.g. the radar got there first
  assert.ok(grid.cache.data);
  const gridCalls = () => src.calls.filter((u) => u.startsWith("https://api.open-meteo.com/") && !u.includes("hourly=")).length;
  assert.equal(gridCalls(), 1);
  const ws = startWeather(store, cfg, { fetch: src.fetch, now: c.now, grid });
  t.after(ws.stop);
  await ws.ready;
  assert.equal(ws.grid, grid);
  assert.equal(gridCalls(), 1);
  assert.equal((store.getWidget(MAP_ID) as MapWidget).status, "ok");
  // two callers at once share one request
  c.advance(GRID_MIN_INTERVAL_MS);
  await Promise.all([grid.refresh(), ws.refreshMap()]);
  assert.equal(gridCalls(), 2);
});
