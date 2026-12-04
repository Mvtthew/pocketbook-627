import assert from "node:assert/strict";
import { test } from "node:test";
import { DEMO_PAGES, DemoSource } from "../src/demo.js";
import {
  LIMITS,
  orderedWidget,
  Store,
  toAsciiJson,
  type MapWidget,
  type TileWidget,
  type WeatherWidget,
  type Widget,
} from "../src/state.js";

const strip = (w: Widget | undefined) => ({ ...w, updatedAt: undefined });

test("version increments once per changing update, not on no-op updates", () => {
  const store = new Store({ title: "T", initialVersion: 5 });
  let events = 0;
  store.on("change", () => events++);
  assert.equal(store.update({ a: { value: "1" }, b: { value: "2" } }), true);
  assert.equal(store.getVersion(), 6);
  assert.equal(store.update({ a: { value: "1" } }), false);
  assert.equal(store.getVersion(), 6);
  store.setTile("a", { status: "warn" });
  assert.equal(store.getVersion(), 7);
  assert.equal(events, 2);
});

test("new tiles default title to id and status to unknown; empty detail removes it", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.setTile("x", { value: "9", detail: "hi" });
  assert.deepEqual(strip(store.getWidget("x")), {
    type: "tile",
    id: "x",
    title: "x",
    value: "9",
    status: "unknown",
    detail: "hi",
    updatedAt: undefined,
  });
  store.setTile("x", { detail: "", description: "" });
  assert.equal("detail" in store.getWidget("x")!, false);
  assert.equal(store.hasWidget("x"), true);
  assert.equal(store.hasWidget("y"), false);
});

test("default page is main; state has pages and no tiles", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  assert.deepEqual(store.getState().pages, [{ id: "main", title: "", widgets: [] }]);
  store.setTile("a", { value: "1" });
  const state = store.getState();
  assert.equal("tiles" in state, false);
  assert.deepEqual(state.pages.map((p) => [p.id, p.widgets.map((w) => w.id)]), [["main", ["a"]]]);
});

test("a new widget with page creates that page in order; page is ignored after creation", () => {
  const store = new Store({ title: "T", initialVersion: 1, pages: [{ id: "one", title: "One", cols: 9, rows: 0 }] });
  store.update({ a: { value: "1" }, b: { page: "p2", value: "2" }, c: { page: "p3", value: "3" } });
  store.setTile("a", { page: "p3", value: "4" });
  const pages = store.getState().pages;
  assert.deepEqual(
    pages.map((p) => ({ ...p, widgets: p.widgets.map((w) => w.id) })),
    [
      { id: "one", title: "One", cols: 4, widgets: ["a"] },
      { id: "p2", title: "p2", widgets: ["b"] },
      { id: "p3", title: "p3", widgets: ["c"] },
    ],
  );
  assert.equal(store.getWidget("a")!.type, "tile");
});

test("w and h are cut to the grid; null removes them", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.setTile("a", { value: "1", w: 9, h: 0 });
  assert.equal(store.getWidget("a")!.w, 4);
  assert.equal(store.getWidget("a")!.h, 1);
  store.setTile("a", { w: 2.7, h: 7 });
  assert.equal(store.getWidget("a")!.w, 2);
  assert.equal(store.getWidget("a")!.h, 6);
  store.setTile("a", { w: null });
  assert.equal("w" in store.getWidget("a")!, false);
});

test("line keeps the last 120 values, bar the first 24 values and labels", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const values = Array.from({ length: 200 }, (_, i) => i);
  store.update({
    l: { type: "line", series: [{ label: "s", values: [...values, NaN] }] },
    b: { type: "bar", series: [{ values }], labels: values.map(String) },
  });
  const l = store.getWidget("l") as Extract<Widget, { type: "line" }>;
  assert.deepEqual(l.series[0]!.values, values.slice(-120));
  const b = store.getWidget("b") as Extract<Widget, { type: "bar" }>;
  assert.deepEqual(b.series[0]!.values, values.slice(0, 24));
  assert.deepEqual(b.labels, values.slice(0, 24).map(String));
});

test("4 series -> 3, 7 segments -> 6, negative segment -> 0, shade cut to 0..15", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.update({
    l: { type: "line", series: [1, 2, 3, 4].map((n) => ({ label: `s${n}`, values: [n], shade: n * 10 })) },
    d: {
      type: "donut",
      segments: Array.from({ length: 7 }, (_, i) => ({ label: `g${i}`, value: i === 0 ? -5 : i, shade: -1 })),
    },
  });
  const l = store.getWidget("l") as Extract<Widget, { type: "line" }>;
  assert.deepEqual(l.series.map((s) => s.shade), [10, 15, 15]);
  assert.equal(l.series.length, 3);
  const d = store.getWidget("d") as Extract<Widget, { type: "donut" }>;
  assert.equal(d.segments.length, 6);
  assert.deepEqual(d.segments[0], { label: "g0", value: 0, shade: 0 });
});

test("equal chart data does not bump the version; one changed point does", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const patch = () => ({ type: "line" as const, series: [{ label: "a", values: [1, 2, 3] }], min: 0 });
  store.setTile("l", patch());
  const v = store.getVersion();
  assert.equal(store.setTile("l", patch()), false);
  assert.equal(store.getVersion(), v);
  assert.equal(store.setTile("l", { series: [{ label: "a", values: [1, 2, 4] }] }), true);
  assert.equal(store.getVersion(), v + 1);
});

test("type-specific fields apply only to matching types; patchError names the mismatch", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.update({
    t: { value: "1" },
    l: { type: "line", series: [{ values: [1] }] },
    d: { type: "donut", segments: [{ label: "a", value: 1 }] },
  });
  const v = store.getVersion();
  // a tile ignores chart fields: no new keys, no version bump
  assert.equal(store.setTile("t", { series: [{ values: [1] }], segments: [], labels: ["x"], min: 0, legend: true }), false);
  assert.equal(store.getVersion(), v);
  assert.deepEqual(Object.keys(store.getWidget("t")!).sort(), ["id", "status", "title", "type", "updatedAt", "value"]);
  // line: labels and segments ignored, series/min applied
  store.setTile("l", { labels: ["x"], segments: [{ label: "a", value: 1 }], min: 0, value: "5", unit: "%" });
  const l = store.getWidget("l") as unknown as Record<string, unknown>;
  assert.deepEqual([l.labels, l.segments, l.min, l.value, l.unit], [undefined, undefined, 0, "5", "%"]);
  // donut: series ignored
  store.setTile("d", { series: [{ values: [1] }], legend: true });
  assert.equal("series" in store.getWidget("d")!, false);
  assert.equal((store.getWidget("d") as unknown as Record<string, unknown>).legend, true);

  assert.match(store.patchError("t", { series: [] })!, /series applies to line, bar, weather widgets; t is a tile/);
  assert.match(store.patchError("l", { labels: [] })!, /labels applies to bar/);
  assert.match(store.patchError("d", { min: 0 })!, /min applies to line, bar/);
  assert.match(store.patchError("new", { segments: [] })!, /new is a tile/);
  assert.match(store.patchError("new", { type: "line", segments: [] })!, /new is a line/);
  // an existing widget keeps its type, whatever patch.type says
  assert.match(store.patchError("t", { type: "line", series: [] })!, /t is a tile/);
  assert.equal(store.patchError("new", { type: "bar", series: [], labels: [], min: 0, max: 1, legend: true }), undefined);
  assert.equal(store.patchError("l", { value: "1", unit: "x", series: [] }), undefined);
});

test("at most 8 pages and 32 widgets per page", () => {
  const pages = Array.from({ length: 10 }, (_, i) => ({ id: `p${i}`, title: "" }));
  const store = new Store({ title: "T", initialVersion: 1, pages });
  assert.equal(store.getState().pages.length, 8);
  assert.match(store.patchError("x", { page: "p9" })!, /at most 8 pages/);
  assert.equal(store.setTile("x", { page: "p9", value: "1" }), false);
  assert.equal(store.hasWidget("x"), false);
  assert.equal(store.patchError("x", { page: "p7" }), undefined);

  const patches: Record<string, { value: string }> = {};
  for (let i = 0; i < 40; i++) patches[`w${i}`] = { value: String(i) };
  store.update(patches);
  assert.equal(store.getState().pages[0]!.widgets.length, 32);
  assert.equal(store.hasWidget("w32"), false);
  assert.match(store.patchError("w32", {})!, /page p0 already has 32 widgets/);
  // existing widgets on a full page can still change
  assert.equal(store.patchError("w0", { value: "x" }), undefined);
  assert.equal(store.setTile("w0", { value: "x" }), true);
});

test("orderedWidget uses the fixed key order and leaves out undefined keys", () => {
  const w = {
    updatedAt: "t",
    detail: "d",
    status: "ok",
    legend: true,
    max: 9,
    min: 0,
    labels: ["x"],
    series: [{ values: [1] }],
    description: "desc",
    unit: "u",
    value: "v",
    h: 1,
    w: 2,
    title: "T",
    id: "i",
    type: "bar",
    segments: undefined,
  } as unknown as Widget;
  assert.deepEqual(Object.keys(orderedWidget(w)), [
    "type", "id", "title", "w", "h", "value", "unit", "description", "series", "labels",
    "min", "max", "legend", "status", "detail", "updatedAt",
  ]);
});

test("state JSON is ASCII only", () => {
  const json = toAsciiJson({ s: "zażółć 25°C" });
  assert.match(json, /^[\x00-\x7e]*$/);
  assert.deepEqual(JSON.parse(json), { s: "zażółć 25°C" });
});

function demoStore(ticks: number) {
  let seed = 1;
  const rng = () => ((seed = (seed * 16807) % 2147483647) / 2147483647);
  const src = new DemoSource(rng, () => new Date("2026-01-01T12:34:56Z"), Date.parse("2026-01-01T10:00:00Z"));
  const store = new Store({ title: "Demo", initialVersion: 1, pages: DEMO_PAGES });
  const builds = new Set<string>();
  for (let i = 0; i < ticks; i++) {
    store.update(src.next());
    builds.add(store.getWidget("build")!.status);
  }
  return { store, builds };
}

test("demo gives two pages: six tiles on overview, charts on trends", () => {
  const { store, builds } = demoStore(3);
  const state = store.getState();
  assert.equal("tiles" in state, false);
  assert.deepEqual(
    state.pages.map((p) => [p.id, p.title, p.cols, p.widgets.map((w) => `${w.id}:${w.type}`)]),
    [
      ["overview", "Overview", 2, ["cpu:tile", "ram:tile", "disk:tile", "uptime:tile", "build:tile", "clock:tile"]],
      ["trends", "Trends", 2, ["cpu_hist:line", "disk_use:donut", "requests:bar", "ram_hist:line"]],
    ],
  );
  for (const p of state.pages) {
    for (const w of p.widgets) {
      if ("value" in w && w.value !== undefined) assert.equal(typeof w.value, "string");
      assert.ok(["ok", "warn", "error", "unknown"].includes(w.status));
    }
  }
  assert.deepEqual([...builds].sort(), ["error", "ok", "warn"]);
  assert.equal((store.getWidget("uptime") as TileWidget).value, "2h 34m");
  assert.equal(store.getWidget("uptime")!.description, "since server start");
  assert.equal((store.getWidget("clock") as TileWidget).value, "12:34:56");
  const req = store.getWidget("requests") as Extract<Widget, { type: "bar" }>;
  assert.deepEqual(req.labels, ["-2", "-1", "now"]);
  assert.deepEqual(req.series.map((s) => s.values.length), [3, 3]);
});

test("demo histories are numbers, grow per tick and stop at 60 (bars at 6)", () => {
  const { store } = demoStore(70);
  const cpu = store.getWidget("cpu_hist") as Extract<Widget, { type: "line" }>;
  assert.deepEqual(cpu.series.map((s) => s.label), ["CPU", "RAM"]);
  for (const id of ["cpu_hist", "ram_hist"]) {
    const w = store.getWidget(id) as Extract<Widget, { type: "line" }>;
    for (const s of w.series) {
      assert.equal(s.values.length, 60);
      assert.ok(s.values.every((v) => typeof v === "number" && Number.isFinite(v)));
    }
  }
  assert.equal(cpu.value, String(cpu.series[0]!.values.at(-1)));
  const req = store.getWidget("requests") as Extract<Widget, { type: "bar" }>;
  assert.deepEqual(req.labels, ["-5", "-4", "-3", "-2", "-1", "now"]);
  for (const v of req.series[0]!.values) assert.ok(v >= 80 && v <= 150);
  for (const v of req.series[1]!.values) assert.ok(v >= 0 && v <= 8);
  const disk = store.getWidget("disk_use") as Extract<Widget, { type: "donut" }>;
  assert.equal(disk.segments.reduce((a, s) => a + s.value, 0), 100);
  assert.equal(disk.value, String(disk.segments[0]!.value));
});

const WEATHER_KEY_ORDER = [
  "type", "id", "title", "w", "h", "value", "unit", "description", "series", "labels", "min", "max",
  "icon", "night", "condition", "facts", "marks", "now", "status", "detail", "updatedAt",
];

test("weather and map keys come out in the protocol.md order", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  // patch keys deliberately in reverse order
  store.update({
    wx: {
      detail: "d", status: "ok", now: 1, marks: ["a", "b"], facts: [{ label: "Wind", value: "3 m/s" }],
      condition: "Snow", night: true, icon: "snow", max: 5, min: -5, labels: ["1", "2"],
      series: [{ values: [1, 2] }], description: "x", unit: "C", value: "1", h: 1, w: 1, title: "W", type: "weather",
    },
    mp: { status: "warn", height: 20, width: 10, src: "/api/map.gray?v=0123456789abcdef", title: "Map", type: "map", detail: "d" },
  });
  assert.deepEqual(Object.keys(store.getWidget("wx")!), WEATHER_KEY_ORDER);
  assert.deepEqual(Object.keys(store.getWidget("mp")!), ["type", "id", "title", "src", "width", "height", "status", "detail", "updatedAt"]);
  // same order in the JSON document
  const doc = JSON.parse(store.getStateJson());
  assert.deepEqual(Object.keys(doc.pages[0].widgets[0]), WEATHER_KEY_ORDER);
});

test("new weather and map widgets: defaults", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.update({ wx: { type: "weather" }, mp: { type: "map" }, mq: { type: "map", width: 734, height: 952 } });
  assert.deepEqual(strip(store.getWidget("wx")), {
    type: "weather", id: "wx", title: "wx", value: "", series: [], status: "unknown", updatedAt: undefined,
  });
  assert.deepEqual(strip(store.getWidget("mp")), {
    type: "map", id: "mp", title: "mp", width: 1, height: 1, status: "unknown", updatedAt: undefined,
  });
  const mq = store.getWidget("mq") as MapWidget;
  assert.deepEqual([mq.width, mq.height, "src" in mq], [734, 952, false]);
  // an empty value on weather stays as ""
  store.setTile("wx", { value: "3" });
  store.setTile("wx", { value: "" });
  assert.equal((store.getWidget("wx") as WeatherWidget).value, "");
});

test("weather cuts: facts 6, marks 24, labels 24, series 1 x 24, now 0..23", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const n30 = Array.from({ length: 30 }, (_, i) => i);
  store.setTile("wx", {
    type: "weather",
    facts: [
      { label: "", value: "skipped" },
      ...Array.from({ length: 8 }, (_, i) => ({ label: `f${i}`, value: `v${i}` })),
    ],
    marks: [...n30.map(String).slice(0, 2), 7 as unknown as string, ...n30.map(String)],
    labels: n30.map(String),
    series: [{ label: "t", values: [...n30, NaN], shade: 3 }, { values: [1] }],
    now: 4,
  });
  const w = store.getWidget("wx") as WeatherWidget;
  assert.equal(w.facts!.length, LIMITS.maxFacts);
  assert.deepEqual(w.facts![0], { label: "f0", value: "v0" });
  assert.equal(w.marks!.length, 24);
  assert.deepEqual(w.marks!.slice(0, 4), ["0", "1", "", "0"]);
  assert.equal(w.labels!.length, LIMITS.maxWeatherPoints);
  assert.equal(w.series.length, 1);
  assert.deepEqual(w.series[0]!.values, n30.slice(0, 24));
  assert.equal(w.now, 4);

  for (const bad of [-1, 24, 2.5, null]) {
    store.setTile("wx", { now: 4 });
    store.setTile("wx", { now: bad });
    assert.equal("now" in store.getWidget("wx")!, false, String(bad));
  }
  store.setTile("wx", { now: 23, icon: "rain", condition: "Rain" });
  store.setTile("wx", { icon: "", condition: "" });
  const w2 = store.getWidget("wx") as WeatherWidget;
  assert.deepEqual([w2.now, w2.icon, w2.condition], [23, undefined, undefined]);
});

test("map: width/height clamped to 1..1024; empty or null src removes it", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.setTile("mp", { type: "map", width: 5000, height: 0, src: "/api/map.gray?v=1" });
  let m = store.getWidget("mp") as MapWidget;
  assert.deepEqual([m.width, m.height, m.src], [1024, 1, "/api/map.gray?v=1"]);
  store.setTile("mp", { width: 734.9, height: 952 });
  m = store.getWidget("mp") as MapWidget;
  assert.deepEqual([m.width, m.height], [734, 952]);
  store.setTile("mp", { src: "" });
  assert.equal("src" in store.getWidget("mp")!, false);
  store.setTile("mp", { src: "/x" });
  store.setTile("mp", { src: null });
  assert.equal("src" in store.getWidget("mp")!, false);
});

test("weather and map fields apply only to their type", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.update({ t: { value: "1" }, mp: { type: "map" }, wx: { type: "weather" } });
  const v = store.getVersion();
  assert.equal(store.setTile("t", { icon: "snow", facts: [{ label: "a", value: "b" }], now: 1, src: "/x", width: 5 }), false);
  assert.equal(store.setTile("mp", { icon: "snow", series: [{ values: [1] }], value: "5" }), true); // value applies to all
  assert.equal("icon" in store.getWidget("mp")!, false);
  assert.equal(store.setTile("wx", { src: "/x", width: 5, segments: [] }), false);
  assert.equal(store.getVersion(), v + 1);
  assert.match(store.patchError("t", { now: 1 })!, /now applies to weather widgets; t is a tile/);
  assert.match(store.patchError("wx", { src: null })!, /src applies to map widgets; wx is a weather/);
  assert.equal(store.patchError("wx", { series: [], labels: [], min: 0, marks: [], night: false }), undefined);
});

test("map replay fields: key order, map only, empty/null/invalid removes them", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  // patch keys deliberately in reverse order
  store.update({
    rd: {
      status: "ok", replayHoldMs: 2000, replayFrameMs: 1000, replaySrc: "/api/radar/replay.gray?v=8c41e0a9d27b3f56",
      height: 20, width: 10, src: "/api/radar.gray?v=0123456789abcdef", title: "Radar", type: "map", page: "radar",
    },
    t: { value: "1" },
  });
  const keys = ["type", "id", "title", "src", "width", "height", "replaySrc", "replayFrameMs", "replayHoldMs", "status", "updatedAt"];
  assert.deepEqual(Object.keys(store.getWidget("rd")!), keys);
  const doc = JSON.parse(store.getStateJson());
  const rd = doc.pages.find((p: { id: string }) => p.id === "radar").widgets[0];
  assert.deepEqual(Object.keys(rd), keys);
  assert.deepEqual([rd.replaySrc, rd.replayFrameMs, rd.replayHoldMs], ["/api/radar/replay.gray?v=8c41e0a9d27b3f56", 1000, 2000]);

  // a hold of 0 is a valid value
  store.setTile("rd", { replayHoldMs: 0 });
  assert.equal((store.getWidget("rd") as MapWidget).replayHoldMs, 0);
  store.setTile("rd", { replaySrc: "", replayFrameMs: null, replayHoldMs: 1.5 });
  let m = store.getWidget("rd") as MapWidget;
  assert.deepEqual(["replaySrc" in m, "replayFrameMs" in m, "replayHoldMs" in m], [false, false, false]);
  store.setTile("rd", { replaySrc: "/x", replayFrameMs: 500, replayHoldMs: 100 });
  store.setTile("rd", { replaySrc: null, replayFrameMs: -1, replayHoldMs: null });
  m = store.getWidget("rd") as MapWidget;
  assert.deepEqual(["replaySrc" in m, "replayFrameMs" in m, "replayHoldMs" in m], [false, false, false]);
  assert.equal(m.src, "/api/radar.gray?v=0123456789abcdef"); // src untouched

  // only for map widgets
  const v = store.getVersion();
  assert.equal(store.setTile("t", { replaySrc: "/x", replayFrameMs: 1000, replayHoldMs: 2000 }), false);
  assert.equal(store.getVersion(), v);
  assert.match(store.patchError("t", { replaySrc: "/x" })!, /replaySrc applies to map widgets; t is a tile/);
  assert.match(store.patchError("t", { replayFrameMs: 1 })!, /replayFrameMs applies to map widgets/);
  assert.match(store.patchError("t", { replayHoldMs: null })!, /replayHoldMs applies to map widgets/);
  assert.equal(store.patchError("rd", { replaySrc: "/x", replayFrameMs: 1, replayHoldMs: 0 }), undefined);
});

test("an identical map or weather patch does not bump the version", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const map = () => ({ type: "map" as const, title: "Map", src: "/api/map.gray?v=0123456789abcdef", width: 734, height: 952, status: "ok" as const });
  const wx = () => ({
    type: "weather" as const, value: "-2.4", unit: "°C", icon: "snow", night: false, condition: "Light snow",
    facts: [{ label: "Wind", value: "3 m/s" }], series: [{ values: [1, 2, 3] }], labels: ["10", "11", "12"],
    marks: ["1°", "", "3°"], now: 1,
  });
  store.update({ mp: map(), wx: wx() });
  const v = store.getVersion();
  assert.equal(store.update({ mp: map(), wx: wx() }), false);
  assert.equal(store.getVersion(), v);
  assert.equal(store.update({ mp: { ...map(), src: "/api/map.gray?v=fedcba9876543210" } }), true);
  assert.equal(store.getVersion(), v + 1);
});

test("Rzeszów and °C are \\u escapes in getStateJson() and decode back", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  store.setTile("wx", { type: "weather", title: "Rzeszów, Podkarpackie", value: "-2.4", unit: "°C" });
  const json = store.getStateJson();
  assert.ok(json.includes("Rzesz\\u00f3w"), json);
  assert.ok(json.includes('"\\u00b0C"'), json);
  assert.ok(/^[\x00-\x7f]*$/.test(json));
  const w = JSON.parse(json).pages[0].widgets[0];
  assert.deepEqual([w.title, w.unit], ["Rzeszów, Podkarpackie", "°C"]);
});

test("refreshSec: written after rows, cut to 10..86400, 0 or missing leaves it out", () => {
  const store = new Store({
    title: "T",
    initialVersion: 1,
    pages: [
      { id: "a", title: "A", cols: 2, rows: 3, refreshSec: 60 },
      { id: "b", title: "B", refreshSec: 0 },
      { id: "c", title: "C", refreshSec: 3 },
      { id: "d", title: "D", refreshSec: 999999 },
      { id: "e", title: "E" },
    ],
  });
  const pages = store.getState().pages;
  assert.deepEqual(Object.keys(pages[0]!), ["id", "title", "cols", "rows", "refreshSec", "widgets"]);
  assert.deepEqual(pages.map((p) => p.refreshSec), [60, undefined, 10, 86400, undefined]);
  assert.equal("refreshSec" in pages[1]!, false);
  assert.deepEqual(
    DEMO_PAGES.map((p) => [p.id, p.refreshSec]),
    [["overview", 60], ["trends", 300]],
  );
});

test("page tags: rev moves only for the changed page; a new page moves every tag", () => {
  const store = new Store({ title: "T", initialVersion: 10, pages: [{ id: "a", title: "A" }, { id: "b", title: "B" }] });
  assert.equal(store.getPageTag("a"), "a.10");
  assert.equal(store.getPageTag("b"), "b.10");
  assert.equal(store.getPageTag("nope"), undefined);

  store.update({ x: { page: "a", value: "1" } });
  assert.equal(store.getVersion(), 11);
  assert.equal(store.getPageTag("a"), "a.11");
  assert.equal(store.getPageTag("b"), "b.10");

  store.update({ x: { value: "1" } }); // no change
  assert.equal(store.getPageTag("a"), "a.11");

  store.update({ x: { value: "2" }, y: { page: "b", value: "1" } }); // both pages in one change
  assert.equal(store.getPageTag("a"), "a.12");
  assert.equal(store.getPageTag("b"), "b.12");

  store.update({ y: { value: "2" } });
  assert.equal(store.getPageTag("a"), "a.12");
  assert.equal(store.getPageTag("b"), "b.13");

  store.update({ z: { page: "c", value: "1" } }); // new page: the page list changed
  assert.equal(store.getPageTag("a"), "a.14");
  assert.equal(store.getPageTag("b"), "b.14");
  assert.equal(store.getPageTag("c"), "c.14");
});
