import assert from "node:assert/strict";
import test from "node:test";
import { loadConfig, MAP_MIN_HEIGHT, withPageRefresh } from "../src/config.js";

test("WEATHER_TZ must be a known IANA time zone", () => {
  assert.equal(loadConfig({}).weatherTz, "Europe/Warsaw");
  assert.equal(loadConfig({ WEATHER_TZ: " UTC " }).weatherTz, "UTC");
  assert.equal(loadConfig({ WEATHER_TZ: "America/New_York" }).weatherTz, "America/New_York");
  assert.throws(() => loadConfig({ WEATHER_TZ: "Europe/Warsw" }), /WEATHER_TZ must be an IANA time zone .*"Europe\/Warsw"/);
});

test("MAP_HEIGHT leaves at least 200 px of map above the 104 px legend", () => {
  assert.equal(MAP_MIN_HEIGHT, 304);
  assert.equal(loadConfig({ MAP_HEIGHT: "304" }).mapHeight, 304);
  assert.throws(() => loadConfig({ MAP_HEIGHT: "303" }), /MAP_HEIGHT must be >= 304 \(the 104 px legend plus at least 200 px of map\), got 303/);
  assert.throws(() => loadConfig({ MAP_HEIGHT: "100" }), /MAP_HEIGHT must be >= 304/);
  assert.throws(() => loadConfig({ MAP_HEIGHT: "1025" }), /MAP_HEIGHT must be an integer in 1\.\.1024/);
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
