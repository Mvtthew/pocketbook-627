import assert from "node:assert/strict";
import { after, before, describe, test } from "node:test";
import { createHash } from "node:crypto";
import http from "node:http";
import { createServer, type MapImage } from "../src/server.js";
import { Store } from "../src/state.js";
import { openSse, parseEvents, startHarness, type Harness } from "./helpers.js";

const json = (res: Response): Promise<any> => res.json(); // eslint-disable-line @typescript-eslint/no-explicit-any

describe("HTTP API", () => {
  let h: Harness;
  before(async () => {
    h = await startHarness();
  });
  after(() => h.close());

  test("GET /api/health", async () => {
    const res = await fetch(`${h.base}/api/health`);
    assert.equal(res.status, 200);
    assert.deepEqual(await json(res), { ok: true });
  });

  test("GET /api/state returns the state with an ETag keyed on version", async () => {
    const res = await fetch(`${h.base}/api/state`);
    assert.equal(res.status, 200);
    assert.match(res.headers.get("content-type")!, /^application\/json/);
    const body = await json(res);
    assert.equal(res.headers.get("etag"), `"${body.version}"`);
    assert.equal(body.version, h.store.getVersion());
    assert.equal(body.title, "Test");
    assert.match(body.updatedAt, /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$/);
    assert.equal(body.tiles, undefined);
    assert.deepEqual(body.pages.map((p: { id: string }) => p.id), ["main"]);
    assert.deepEqual(
      body.pages[0].widgets.map((t: { id: string; value: string; status: string }) => [t.id, t.value, t.status]),
      [["cpu", "37", "ok"], ["build", "passing", "ok"]],
    );
  });

  test("If-None-Match: 304 while unchanged, 200 with new ETag after a change", async () => {
    const first = await fetch(`${h.base}/api/state`);
    const etag = first.headers.get("etag")!;
    await first.arrayBuffer();

    const notModified = await fetch(`${h.base}/api/state`, { headers: { "If-None-Match": etag } });
    assert.equal(notModified.status, 304);
    assert.equal(notModified.headers.get("etag"), etag);
    assert.equal((await notModified.arrayBuffer()).byteLength, 0);

    const weak = await fetch(`${h.base}/api/state`, { headers: { "If-None-Match": `W/${etag}` } });
    assert.equal(weak.status, 304);

    h.store.setTile("cpu", { value: "99", status: "error" });
    const changed = await fetch(`${h.base}/api/state`, { headers: { "If-None-Match": etag } });
    assert.equal(changed.status, 200);
    assert.notEqual(changed.headers.get("etag"), etag);
    const body = await json(changed);
    assert.equal(body.pages[0].widgets[0].value, "99");
  });

  test("POST /api/tiles/:id updates a tile and validates input", async () => {
    const v0 = h.store.getVersion();
    const ok = await fetch(`${h.base}/api/tiles/build`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ value: "failed", status: "error", detail: "#2" }),
    });
    assert.equal(ok.status, 200);
    const body = await json(ok);
    assert.equal(body.version, v0 + 1);
    assert.equal(body.tile.status, "error");

    const created = await fetch(`${h.base}/api/tiles/temp`, { method: "POST", body: JSON.stringify({ value: 21.5, unit: "C" }) });
    assert.equal(created.status, 201);
    assert.equal((await json(created)).tile.value, "21.5");

    const bad = await fetch(`${h.base}/api/tiles/build`, { method: "POST", body: JSON.stringify({ status: "bad" }) });
    assert.equal(bad.status, 400);
    const notJson = await fetch(`${h.base}/api/tiles/build`, { method: "POST", body: "{" });
    assert.equal(notJson.status, 400);
  });

  test("POST with page creates the page; bad page id is 400", async () => {
    const res = await fetch(`${h.base}/api/tiles/p2tile`, { method: "POST", body: JSON.stringify({ page: "p2", value: "1" }) });
    assert.equal(res.status, 201);
    const state = await json(await fetch(`${h.base}/api/state`));
    const p2 = state.pages.find((p: { id: string }) => p.id === "p2");
    assert.deepEqual(p2.widgets.map((w: { id: string }) => w.id), ["p2tile"]);
    assert.equal(p2.title, "p2");

    const bad = await fetch(`${h.base}/api/tiles/x`, { method: "POST", body: JSON.stringify({ page: "bad id!", value: "1" }) });
    assert.equal(bad.status, 400);
    assert.match((await json(bad)).error, /page/);
  });

  test("POST chart widgets: donut segments and line series come back normalized", async () => {
    const donut = await fetch(`${h.base}/api/tiles/pie`, {
      method: "POST",
      body: JSON.stringify({ type: "donut", title: "Pie", segments: [{ label: "a", value: 3 }, { label: "b", value: 1, shade: 20 }], legend: true }),
    });
    assert.equal(donut.status, 201);
    const d = (await json(donut)).tile;
    assert.equal(d.type, "donut");
    assert.deepEqual(d.segments, [{ label: "a", value: 3 }, { label: "b", value: 1, shade: 15 }]);
    assert.equal(d.legend, true);

    const line = await fetch(`${h.base}/api/tiles/temp_hist`, {
      method: "POST",
      body: JSON.stringify({ type: "line", w: 2, min: 0, max: 40, series: [{ label: "C", values: [20, 21.5, 22] }] }),
    });
    assert.equal(line.status, 201);
    const l = (await json(line)).tile;
    assert.deepEqual([l.type, l.w, l.min, l.max, l.series], ["line", 2, 0, 40, [{ label: "C", values: [20, 21.5, 22] }]]);
  });

  test("POST rejects bad chart shapes with 400", async () => {
    const bodies = [
      { series: "x" },
      { series: [{ values: ["1"] }] },
      { segments: [{ label: "a" }] },
      { labels: [1] },
      { type: "pie" },
      { w: 0 },
      { h: 1.5 },
      { min: "0" },
      { legend: "yes" },
      {},
    ];
    for (const b of bodies) {
      const res = await fetch(`${h.base}/api/tiles/cpu`, { method: "POST", body: JSON.stringify(b) });
      assert.equal(res.status, 400, JSON.stringify(b));
      assert.equal(typeof (await json(res)).error, "string");
    }
  });

  test("POST of fields for another widget type is 400 and changes nothing", async () => {
    const v0 = h.store.getVersion();
    const cases: [string, unknown, RegExp][] = [
      ["cpu", { series: [{ values: [1] }] }, /series applies to line, bar, weather widgets; cpu is a tile/],
      ["cpu", { type: "line", series: [{ values: [1] }] }, /cpu is a tile/],
      ["newtile", { value: "1", segments: [{ label: "a", value: 1 }] }, /segments applies to donut/],
      ["newline", { type: "line", labels: ["a"] }, /labels applies to bar/],
    ];
    for (const [id, body, re] of cases) {
      const res = await fetch(`${h.base}/api/tiles/${id}`, { method: "POST", body: JSON.stringify(body) });
      assert.equal(res.status, 400, JSON.stringify(body));
      assert.match((await json(res)).error, re);
    }
    assert.equal(h.store.getVersion(), v0);
    assert.equal(h.store.hasWidget("newtile"), false);
    assert.equal("series" in h.store.getWidget("cpu")!, false);
  });

  test("POST beyond 8 pages is 400", async () => {
    const n = h.store.getState().pages.length;
    for (let i = n; i < 8; i++) {
      const res = await fetch(`${h.base}/api/tiles/pg${i}`, { method: "POST", body: JSON.stringify({ page: `pg${i}`, value: "1" }) });
      assert.equal(res.status, 201);
    }
    const res = await fetch(`${h.base}/api/tiles/pg8`, { method: "POST", body: JSON.stringify({ page: "pg8", value: "1" }) });
    assert.equal(res.status, 400);
    assert.match((await json(res)).error, /at most 8 pages/);
  });

  test("unknown path is 404, wrong method is 405", async () => {
    assert.equal((await fetch(`${h.base}/nope`)).status, 404);
    const r = await fetch(`${h.base}/api/state`, { method: "DELETE" });
    assert.equal(r.status, 405);
    assert.equal(r.headers.get("allow"), "GET, HEAD");
  });
});

describe("SSE /api/events", () => {
  let h: Harness;
  before(async () => {
    h = await startHarness(1);
  });
  after(() => h.close());

  test("first message: retry, then id/event/data with the full state on one line", async () => {
    const conn = await openSse(`${h.base}/api/events`);
    try {
      assert.equal(conn.status, 200);
      assert.match(conn.headers["content-type"]!, /^text\/event-stream/);
      assert.equal(conn.headers["content-encoding"], undefined);
      const raw = await conn.waitFor("event: state");
      await conn.waitFor(/data: .*\n\n/);
      assert.ok(conn.received().startsWith("retry: 5000\n\n"));
      const [retry, ev] = parseEvents(conn.received());
      assert.equal(retry!.retry, "5000");
      assert.equal(ev!.id, String(h.store.getVersion()));
      assert.equal(ev!.event, "state");
      assert.deepEqual(JSON.parse(ev!.data!), h.store.getState());
      assert.ok(raw.length > 0);
    } finally {
      conn.close();
    }
  });

  test("sends a new state event on change and pings", async () => {
    const conn = await openSse(`${h.base}/api/events`);
    try {
      await conn.waitFor(/data: .*\n\n/);
      h.store.setTile("cpu", { value: "55" });
      const v = h.store.getVersion();
      await conn.waitFor(`id: ${v}\n`);
      await conn.waitFor(/data: .*\n\n$/);
      const last = parseEvents(conn.received()).at(-1)!;
      assert.equal(JSON.parse(last.data!).pages[0].widgets[0].value, "55");
      await conn.waitFor(": ping\n\n", 2500);
    } finally {
      conn.close();
    }
  });

  test("Last-Event-ID equal to the current version skips the initial state", async () => {
    const v = h.store.getVersion();
    const conn = await openSse(`${h.base}/api/events`, { "Last-Event-ID": String(v) });
    try {
      await conn.waitFor("retry: 5000\n\n");
      await new Promise((r) => setTimeout(r, 150));
      assert.equal(conn.received().includes("event: state"), false);
      h.store.setTile("cpu", { value: "1" });
      await conn.waitFor(`id: ${v + 1}\n`);
    } finally {
      conn.close();
    }
  });

  test("stale Last-Event-ID gets the current state immediately", async () => {
    const conn = await openSse(`${h.base}/api/events`, { "Last-Event-ID": "1" });
    try {
      await conn.waitFor(`id: ${h.store.getVersion()}\n`);
    } finally {
      conn.close();
    }
  });

  test("closed clients are unsubscribed", async () => {
    const settle = async (n: number) => {
      for (let i = 0; i < 100 && h.store.listenerCount("change") !== n; i++) await new Promise((r) => setTimeout(r, 10));
    };
    await settle(1); // let connections from earlier tests finish closing
    const before = h.store.listenerCount("change");
    assert.equal(before, 1); // the server's state size check
    const conn = await openSse(`${h.base}/api/events`);
    await conn.waitFor("event: state");
    assert.equal(h.store.listenerCount("change"), before + 1);
    conn.close();
    await settle(before);
    assert.equal(h.store.listenerCount("change"), before);
  });
});

test("server logs a warning when the state JSON is over 256 KiB", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const lines: string[] = [];
  const server = createServer(store, { pingSec: 15, log: (m) => lines.push(m) });
  try {
    assert.equal(lines.length, 0);
    // 32 widgets x 3 series x 120 values of ~19 chars ~ 220 KB; 2 pages > 256 KiB
    const values = Array.from({ length: 120 }, (_, i) => 1000000 + i + 0.123456789);
    const series = [0, 1, 2].map(() => ({ values }));
    for (const page of ["a", "b"]) {
      const patches: Record<string, { type: "line"; page: string; series: typeof series }> = {};
      for (let i = 0; i < 32; i++) patches[`${page}${i}`] = { type: "line", page, series };
      store.update(patches);
    }
    assert.ok(store.getStateJson().length > 256 * 1024);
    const warn = lines.filter((l) => /warning: state v\d+ is \d+ bytes, over the device limit of 262144/.test(l));
    assert.equal(warn.length, 1, lines.join("\n"));
    store.setTile("a0", { title: "x" }); // still over: no second warning
    assert.equal(lines.filter((l) => l.startsWith("warning")).length, 1);
  } finally {
    server.close();
  }
});

function makeImage(width: number, height: number, gray: number): MapImage {
  const pixels = Buffer.alloc(width * height, gray);
  const hash = createHash("sha256").update(pixels).digest("hex").slice(0, 16);
  return { pixels, width, height, hash };
}

/** Raw node:http request, so we see exactly what the server sends (fetch may decode or add headers). */
function rawRequest(url: string, method: string, headers: http.OutgoingHttpHeaders = {}): Promise<{ status: number; headers: http.IncomingHttpHeaders; body: Buffer }> {
  return new Promise((resolve, reject) => {
    const req = http.request(url, { method, headers }, (res) => {
      const chunks: Buffer[] = [];
      res.on("data", (c: Buffer) => chunks.push(c));
      res.on("end", () => resolve({ status: res.statusCode ?? 0, headers: res.headers, body: Buffer.concat(chunks) }));
    });
    req.on("error", reject);
    req.end();
  });
}

describe("GET /api/map.gray", () => {
  let h: Harness;
  let image: MapImage | undefined;
  before(async () => {
    h = await startHarness(15, { mapImage: () => image });
  });
  after(() => h.close());

  test("503 with Retry-After: 30 before the first image", async () => {
    image = undefined;
    const res = await fetch(`${h.base}/api/map.gray`);
    assert.equal(res.status, 503);
    assert.equal(res.headers.get("retry-after"), "30");
    assert.deepEqual(await json(res), { error: "map not ready" });
  });

  test("200: raw gray bytes with the protocol headers, never compressed", async () => {
    image = makeImage(10, 7, 0x88);
    const res = await rawRequest(`${h.base}/api/map.gray`, "GET", { "Accept-Encoding": "gzip, deflate, br" });
    assert.equal(res.status, 200);
    assert.equal(res.headers["content-type"], "application/octet-stream");
    assert.equal(res.headers["content-length"], "70");
    assert.equal(res.headers.etag, `"${image.hash}"`);
    assert.match(res.headers.etag!, /^"[0-9a-f]{16}"$/);
    assert.equal(res.headers["x-image-width"], "10");
    assert.equal(res.headers["x-image-height"], "7");
    assert.equal(res.headers["cache-control"], "no-cache");
    assert.equal(res.headers["content-encoding"], undefined);
    assert.equal(res.body.length, 70);
    assert.ok(res.body.equals(image.pixels));
  });

  test("the query is ignored: ?v=junk still returns the current image", async () => {
    image = makeImage(4, 3, 0x11);
    const res = await fetch(`${h.base}/api/map.gray?v=junk`);
    assert.equal(res.status, 200);
    assert.equal(res.headers.get("etag"), `"${image.hash}"`);
    assert.equal((await res.arrayBuffer()).byteLength, 12);
  });

  test("304 on a matching If-None-Match (strong, weak, *); 200 once the image changes", async () => {
    image = makeImage(4, 3, 0x22);
    const etag = `"${image.hash}"`;
    for (const inm of [etag, `W/${etag}`, `"other", ${etag}`, "*"]) {
      const res = await rawRequest(`${h.base}/api/map.gray`, "GET", { "If-None-Match": inm });
      assert.equal(res.status, 304, inm);
      assert.equal(res.headers.etag, etag);
      assert.equal(res.body.length, 0);
    }
    image = makeImage(4, 3, 0x33);
    const res = await rawRequest(`${h.base}/api/map.gray`, "GET", { "If-None-Match": etag });
    assert.equal(res.status, 200);
    assert.equal(res.headers.etag, `"${image.hash}"`);
    assert.equal(res.body.length, 12);
  });

  test("HEAD: same headers, no body", async () => {
    image = makeImage(6, 5, 0x44);
    const res = await rawRequest(`${h.base}/api/map.gray`, "HEAD");
    assert.equal(res.status, 200);
    assert.equal(res.headers["content-length"], "30");
    assert.equal(res.headers["content-type"], "application/octet-stream");
    assert.equal(res.headers.etag, `"${image.hash}"`);
    assert.equal(res.headers["x-image-width"], "6");
    assert.equal(res.headers["x-image-height"], "5");
    assert.equal(res.body.length, 0);
  });

  test("other methods: 405 with Allow: GET, HEAD", async () => {
    for (const method of ["POST", "PUT", "DELETE"]) {
      const res = await fetch(`${h.base}/api/map.gray`, { method });
      assert.equal(res.status, 405, method);
      assert.equal(res.headers.get("allow"), "GET, HEAD");
      await res.arrayBuffer();
    }
  });

  test("POST type weather or map is 400; POST to an existing weather or map widget is 400", async () => {
    h.store.update({
      wx: { type: "weather", page: "weather", value: "1" },
      mp: { type: "map", page: "map", width: 4, height: 3, src: "/api/map.gray?v=0123456789abcdef" },
    });
    const v0 = h.store.getVersion();
    for (const type of ["weather", "map"]) {
      const res = await fetch(`${h.base}/api/tiles/new_${type}`, { method: "POST", body: JSON.stringify({ type, value: "1" }) });
      assert.equal(res.status, 400, type);
      assert.match((await json(res)).error, /type must be one of tile, line, bar, donut/);
    }
    for (const id of ["wx", "mp"]) {
      const res = await fetch(`${h.base}/api/tiles/${id}`, { method: "POST", body: JSON.stringify({ title: "hijack" }) });
      assert.equal(res.status, 400, id);
      assert.deepEqual(await json(res), { error: `widget ${id} is managed by the server` });
    }
    assert.equal(h.store.getVersion(), v0);
    assert.equal(h.store.hasWidget("new_weather"), false);
    assert.equal(h.store.getWidget("mp")!.title, "mp");
  });
});

describe("GET /api/map.gray without the map", () => {
  test("404 when the option is missing or returns off", async () => {
    for (const opts of [{}, { mapImage: () => "off" as const }]) {
      const h = await startHarness(15, opts);
      try {
        const res = await fetch(`${h.base}/api/map.gray`);
        assert.equal(res.status, 404);
        assert.deepEqual(await json(res), { error: "not found" });
      } finally {
        await h.close();
      }
    }
  });
});

describe("POST auth (API_TOKEN)", () => {
  const token = "s3cret-token-0123456789abcdef";
  const post = (base: string, headers: Record<string, string> = {}) =>
    fetch(`${base}/api/tiles/authtest`, { method: "POST", headers, body: JSON.stringify({ value: "1" }) });

  test("no token configured: POST is open", async () => {
    const h = await startHarness();
    try {
      const res = await post(h.base);
      assert.equal(res.status, 201);
      assert.equal((h.store.getWidget("authtest") as { value?: string } | undefined)?.value, "1");
    } finally {
      await h.close();
    }
  });

  describe("token configured", () => {
    let h: Harness;
    before(async () => {
      h = await startHarness(15, { apiToken: token });
    });
    after(() => h.close());

    test("missing header is 401 and changes nothing", async () => {
      const before = h.store.getVersion();
      const res = await post(h.base);
      assert.equal(res.status, 401);
      assert.match(res.headers.get("www-authenticate")!, /^Bearer/);
      assert.deepEqual(await json(res), { error: "unauthorized" });
      assert.equal(h.store.getVersion(), before);
      assert.equal(h.store.getWidget("authtest"), undefined);
    });

    test("wrong token (same and different length, wrong scheme) is 401", async () => {
      for (const auth of [`Bearer ${token.replace(/.$/, "X")}`, "Bearer short", `Basic ${token}`, token, "Bearer "]) {
        const res = await post(h.base, { Authorization: auth });
        assert.equal(res.status, 401, auth);
        await res.body?.cancel();
      }
      assert.equal(h.store.getWidget("authtest"), undefined);
    });

    test("correct token is accepted", async () => {
      const res = await post(h.base, { Authorization: `Bearer ${token}` });
      assert.equal(res.status, 201);
      assert.equal((h.store.getWidget("authtest") as { value?: string } | undefined)?.value, "1");
    });

    test("GET endpoints stay open", async () => {
      for (const path of ["/api/health", "/api/state"]) {
        const res = await fetch(`${h.base}${path}`);
        assert.equal(res.status, 200, path);
        await res.body?.cancel();
      }
    });
  });
});
