import assert from "node:assert/strict";
import test from "node:test";
import { loadConfig, MAP_MIN_HEIGHT, mapMinHeight, withPageRefresh } from "../src/config.js";

test("WEATHER_TZ must be a known IANA time zone", () => {
  assert.equal(loadConfig({}).weatherTz, "Europe/Warsaw");
  assert.equal(loadConfig({ WEATHER_TZ: " UTC " }).weatherTz, "UTC");
  assert.equal(loadConfig({ WEATHER_TZ: "America/New_York" }).weatherTz, "America/New_York");
  assert.throws(() => loadConfig({ WEATHER_TZ: "Europe/Warsw" }), /WEATHER_TZ must be an IANA time zone .*"Europe\/Warsw"/);
});

test("MAP_HEIGHT leaves at least 200 px of map above the taller legend (104 px map; 102 px radar, 130 px with credits)", () => {
  assert.equal(MAP_MIN_HEIGHT, 304);
  assert.equal(mapMinHeight(true), 330);
  assert.equal(loadConfig({ MAP_HEIGHT: "304" }).mapHeight, 304);
  assert.throws(() => loadConfig({ MAP_HEIGHT: "303" }), /MAP_HEIGHT must be >= 304 \(the 104 px legend plus at least 200 px of map\), got 303/);
  assert.equal(loadConfig({ MAP_HEIGHT: "330", RADAR_CREDITS: "1" }).mapHeight, 330);
  assert.throws(
    () => loadConfig({ MAP_HEIGHT: "329", RADAR_CREDITS: "1" }),
    /MAP_HEIGHT must be >= 330 \(the 130 px legend plus at least 200 px of map, with RADAR_CREDITS\), got 329/,
  );
  assert.throws(() => loadConfig({ MAP_HEIGHT: "1025" }), /MAP_HEIGHT must be an integer in 1\.\.1024/);
});

test("RADAR_CREDITS: off by default; 1/true/yes/on and 0/false/no/off; anything else is an error", () => {
  assert.equal(loadConfig({}).radarCredits, false);
  assert.equal(loadConfig({ RADAR_CREDITS: " " }).radarCredits, false);
  for (const v of ["1", "true", "Yes", " ON "]) assert.equal(loadConfig({ RADAR_CREDITS: v }).radarCredits, true, v);
  for (const v of ["0", "false", "no", "OFF"]) assert.equal(loadConfig({ RADAR_CREDITS: v }).radarCredits, false, v);
  assert.throws(() => loadConfig({ RADAR_CREDITS: "maybe" }), /RADAR_CREDITS must be one of 1, true, yes, on, 0, false, no, off, got "maybe"/);
});

test("radar settings: defaults and ranges", () => {
  const d = loadConfig({});
  assert.equal(d.radarPollSec, 300);
  assert.equal(d.radarHistoryMin, 120);
  assert.equal(d.radarReplayFrameMs, 1000);
  assert.equal(d.radarReplayHoldMs, 2000);
  const c = loadConfig({ RADAR_POLL_SEC: "30", RADAR_HISTORY_MIN: "20", RADAR_REPLAY_FRAME_MS: "250", RADAR_REPLAY_HOLD_MS: "0" });
  assert.deepEqual([c.radarPollSec, c.radarHistoryMin, c.radarReplayFrameMs, c.radarReplayHoldMs], [30, 20, 250, 0]);
  const e = loadConfig({ RADAR_HISTORY_MIN: "120", RADAR_REPLAY_FRAME_MS: "5000", RADAR_REPLAY_HOLD_MS: "10000" });
  assert.deepEqual([e.radarHistoryMin, e.radarReplayFrameMs, e.radarReplayHoldMs], [120, 5000, 10000]);
  assert.throws(() => loadConfig({ RADAR_POLL_SEC: "29" }), /RADAR_POLL_SEC must be an integer >= 30, got "29"/);
  assert.throws(() => loadConfig({ RADAR_HISTORY_MIN: "19" }), /RADAR_HISTORY_MIN must be an integer in 20\.\.120/);
  assert.throws(() => loadConfig({ RADAR_HISTORY_MIN: "121" }), /RADAR_HISTORY_MIN must be an integer in 20\.\.120/);
  assert.throws(() => loadConfig({ RADAR_REPLAY_FRAME_MS: "249" }), /RADAR_REPLAY_FRAME_MS must be an integer in 250\.\.5000/);
  assert.throws(() => loadConfig({ RADAR_REPLAY_FRAME_MS: "5001" }), /RADAR_REPLAY_FRAME_MS/);
  assert.throws(() => loadConfig({ RADAR_REPLAY_HOLD_MS: "-1" }), /RADAR_REPLAY_HOLD_MS must be an integer in 0\.\.10000/);
  assert.throws(() => loadConfig({ RADAR_REPLAY_HOLD_MS: "1.5" }), /RADAR_REPLAY_HOLD_MS/);
});

test("API_TOKEN is optional and trimmed", () => {
  assert.equal(loadConfig({}).apiToken, undefined);
  assert.equal(loadConfig({ API_TOKEN: "  " }).apiToken, undefined);
  assert.equal(loadConfig({ API_TOKEN: " abc " }).apiToken, "abc");
});

test("PAGE_REFRESH_SEC: id=seconds list, 10..86400, applied by withPageRefresh", () => {
  assert.deepEqual(loadConfig({}).pageRefreshSec, {});
  assert.deepEqual(loadConfig({ PAGE_REFRESH_SEC: " " }).pageRefreshSec, {});
  assert.deepEqual(loadConfig({ PAGE_REFRESH_SEC: "map=900, weather = 600,overview=10,," }).pageRefreshSec, {
    map: 900,
    weather: 600,
    overview: 10,
  });
  assert.deepEqual(loadConfig({ PAGE_REFRESH_SEC: "a=86400" }).pageRefreshSec, { a: 86400 });
  for (const bad of ["map", "map=", "map=9", "map=86401", "map=1.5", "map=x", "=60", "bad id=60", "m@p=60"]) {
    assert.throws(() => loadConfig({ PAGE_REFRESH_SEC: bad }), /PAGE_REFRESH_SEC must be a comma-separated list of <page id>=<seconds 10\.\.86400>/, bad);
  }
  const pages = [{ id: "map", title: "M", refreshSec: 900 }, { id: "overview", title: "O", refreshSec: 60 }, { id: "x", title: "X" }];
  assert.deepEqual(withPageRefresh(pages, { map: 300, x: 30, other: 5 }), [
    { id: "map", title: "M", refreshSec: 300 },
    { id: "overview", title: "O", refreshSec: 60 },
    { id: "x", title: "X", refreshSec: 30 },
  ]);
  assert.equal(pages[0]!.refreshSec, 900); // input not changed
});
