import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { fetchForecast, forecastUrl, parseForecast, wmoCondition, wmoIcon } from "../src/weather.js";

const fixture = JSON.parse(
  readFileSync(new URL("../fixtures/open-meteo-forecast.json", import.meta.url), "utf8"),
) as Record<string, unknown>;
const cfg = { weatherLat: 50.04, weatherLon: 22.0, weatherTz: "Europe/Warsaw", weatherLabel: "Rzeszów, Podkarpackie" };

const clone = () => JSON.parse(JSON.stringify(fixture)) as Record<string, any>;

test("forecastUrl asks for the current fields and 4 h back / 5 h ahead in local time", () => {
  const url = new URL(forecastUrl(cfg));
  assert.equal(url.origin + url.pathname, "https://api.open-meteo.com/v1/forecast");
  assert.equal(url.searchParams.get("latitude"), "50.04");
  assert.equal(url.searchParams.get("longitude"), "22");
  assert.equal(url.searchParams.get("timezone"), "Europe/Warsaw");
  assert.equal(url.searchParams.get("hourly"), "temperature_2m");
  assert.equal(url.searchParams.get("past_hours"), "4");
  assert.equal(url.searchParams.get("forecast_hours"), "5");
  for (const f of ["temperature_2m", "cloud_cover", "precipitation", "snowfall", "snow_depth", "weather_code", "is_day"])
    assert.ok(url.searchParams.get("current")!.split(",").includes(f), f);
});

test("the fixture gives the expected widget patch", () => {
  const p = parseForecast(fixture, cfg);
  assert.deepEqual(p, {
    title: "Rzeszów, Podkarpackie",
    value: "0.8",
    unit: "°C",
    icon: "cloudy",
    night: false,
    condition: "Overcast",
    facts: [
      { label: "Clouds", value: "100%" },
      { label: "Precip. 15 min", value: "0.0 mm" },
      { label: "Snowfall 15 min", value: "0.0 cm" },
      { label: "Snow depth", value: "1 cm" },
    ],
    series: [{ values: [0.5, 0.5, 0.5, 0.6, 0.8, 0.8, 0.7, 0.7, 0.6] }],
    labels: ["06", "07", "08", "09", "10", "11", "12", "13", "14"],
    marks: ["1°", "1°", "1°", "1°", "1°", "1°", "1°", "1°", "1°"],
    now: 4,
    detail: "Open-Meteo.com · 10:30",
  });
  assert.equal("status" in p, false);
});

test("negative values format without -0, and snow depth is m x 100 rounded", () => {
  const j = clone();
  j.current.temperature_2m = -0.04;
  j.current.snow_depth = 0.124;
  j.current.precipitation = 0.26;
  j.hourly.temperature_2m = [-0.4, -2.6, 3.5, 0, 0, 0, 0, 0, 0];
  const p = parseForecast(j, cfg);
  assert.equal(p.value, "0.0");
  assert.deepEqual(p.marks!.slice(0, 3), ["0°", "-3°", "4°"]);
  assert.deepEqual(p.facts![3], { label: "Snow depth", value: "12 cm" });
  assert.deepEqual(p.facts![1], { label: "Precip. 15 min", value: "0.3 mm" });
});

test("now is left out when the current hour is not in hourly.time", () => {
  const j = clone();
  j.current.time = "2026-12-04T20:15";
  const p = parseForecast(j, cfg);
  assert.equal("now" in p, false);
  assert.equal(p.detail, "Open-Meteo.com · 20:15");
});

test("null optional fields drop their fact", () => {
  const j = clone();
  j.current.snow_depth = null;
  delete j.current.cloud_cover;
  const p = parseForecast(j, cfg);
  assert.deepEqual(
    p.facts!.map((f) => f.label),
    ["Precip. 15 min", "Snowfall 15 min"],
  );
});

test("WMO icon table", () => {
  const cases: [number, string][] = [
    [0, "clear"],
    [2, "partly"],
    [3, "cloudy"],
    [45, "fog"],
    [51, "drizzle"],
    [56, "sleet"],
    [61, "rain"],
    [71, "snow"],
    [80, "rain"],
    [95, "thunder"],
    [42, ""],
  ];
  for (const [code, icon] of cases) assert.equal(wmoIcon(code, 1).icon, icon, `code ${code}`);
  assert.equal(wmoIcon(61, 1, 0.2, 0).icon, "sleet");
  assert.equal(wmoIcon(51, 1, 0.1, 0).icon, "sleet");
  assert.equal(wmoIcon(71, 1, 0.5, 0.3).icon, "sleet");
  assert.equal(wmoIcon(71, 1, 0.5, 0).icon, "snow");
  assert.equal(wmoIcon(0, 0).night, true);
  assert.equal(wmoIcon(0, 1).night, false);
  assert.equal(wmoCondition(0), "Clear");
  assert.equal(wmoCondition(2), "Partly cloudy");
  assert.equal(wmoCondition(71), "Light snow");
  assert.equal(wmoCondition(42), "");
});

test("is_day 0 sets night in the patch", () => {
  const j = clone();
  j.current.is_day = 0;
  j.current.weather_code = 0;
  const p = parseForecast(j, cfg);
  assert.equal(p.night, true);
  assert.equal(p.icon, "clear");
});

test("a broken body throws", () => {
  const broken: unknown[] = [
    null,
    "x",
    [],
    {},
    { current: fixture.current },
    { hourly: fixture.hourly },
  ];
  const mutate = (f: (j: Record<string, any>) => void) => {
    const j = clone();
    f(j);
    return j;
  };
  broken.push(
    mutate((j) => (j.current.temperature_2m = "1")),
    mutate((j) => (j.current.time = "yesterday")),
    mutate((j) => delete j.current.weather_code),
    mutate((j) => (j.current.cloud_cover = "100")),
    mutate((j) => j.hourly.temperature_2m.pop()),
    mutate((j) => (j.hourly.temperature_2m[2] = null)),
    mutate((j) => (j.hourly.time = [])),
    mutate((j) => (j.hourly.temperature_2m = [])),
  );
  for (const b of broken) assert.throws(() => parseForecast(b, cfg), /open-meteo/, JSON.stringify(b)?.slice(0, 80));
});

test("fetchForecast calls the URL with timeout and User-Agent and parses the body", async () => {
  const calls: { url: string; init?: RequestInit }[] = [];
  const fake: typeof fetch = async (input, init) => {
    calls.push({ url: String(input), init });
    return new Response(JSON.stringify(fixture), { status: 200, headers: { "Content-Type": "application/json" } });
  };
  const p = await fetchForecast(cfg, fake);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].url, forecastUrl(cfg));
  assert.equal(new Headers(calls[0].init?.headers).get("User-Agent"), "pbmonitor-server/0.1");
  assert.ok(calls[0].init?.signal instanceof AbortSignal);
  assert.deepEqual(p, parseForecast(fixture, cfg));
});

test("fetchForecast throws on an HTTP error", async () => {
  const fake: typeof fetch = async () => new Response("{}", { status: 502 });
  await assert.rejects(fetchForecast(cfg, fake), /HTTP 502/);
});
