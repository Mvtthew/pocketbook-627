import assert from "node:assert/strict";
import { test } from "node:test";
import { DEMO_PAGES, DemoSource } from "../src/demo.js";
import { orderedWidget, Store, toAsciiJson, type Widget } from "../src/state.js";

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

  assert.match(store.patchError("t", { series: [] })!, /series applies to line, bar widgets; t is a tile/);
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
      if (w.value !== undefined) assert.equal(typeof w.value, "string");
      assert.ok(["ok", "warn", "error", "unknown"].includes(w.status));
    }
  }
  assert.deepEqual([...builds].sort(), ["error", "ok", "warn"]);
  assert.equal(store.getWidget("uptime")!.value, "2h 34m");
  assert.equal(store.getWidget("uptime")!.description, "since server start");
  assert.equal(store.getWidget("clock")!.value, "12:34:56");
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
