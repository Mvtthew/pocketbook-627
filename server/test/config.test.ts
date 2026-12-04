import assert from "node:assert/strict";
import test from "node:test";
import { loadConfig, MAP_MIN_HEIGHT } from "../src/config.js";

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
