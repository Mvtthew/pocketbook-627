import assert from "node:assert/strict";
import { after, before, describe, test } from "node:test";
import { createHash } from "node:crypto";
import http from "node:http";
import { gunzipSync, gzipSync } from "node:zlib";
import { createServer, type MapImage, type ReplayStrip, type ServerOptions } from "../src/server.js";
import { Store } from "../src/state.js";
import { startHarness, type Harness } from "./helpers.js";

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

test("server logs a warning when the state JSON is over 256 KiB", () => {
  const store = new Store({ title: "T", initialVersion: 1 });
  const lines: string[] = [];
  const server = createServer(store, { log: (m) => lines.push(m) });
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

const GRAY_IMAGES = [
  { path: "/api/map.gray", option: "mapImage", what: "map" },
  { path: "/api/radar.gray", option: "radarImage", what: "radar" },
] as const;

for (const { path, option, what } of GRAY_IMAGES) describe(`GET ${path}`, () => {
  let h: Harness;
  let image: MapImage | undefined;
  before(async () => {
    h = await startHarness({ [option]: () => image });
  });
  after(() => h.close());

  test("503 with Retry-After: 30 before the first image", async () => {
    image = undefined;
    const res = await fetch(`${h.base}${path}`);
    assert.equal(res.status, 503);
    assert.equal(res.headers.get("retry-after"), "30");
    assert.deepEqual(await json(res), { error: `${what} not ready` });
  });

  test("200: raw gray bytes with the protocol headers, never compressed", async () => {
    image = makeImage(10, 7, 0x88);
    const res = await rawRequest(`${h.base}${path}`, "GET", { "Accept-Encoding": "gzip, deflate, br" });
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
    const res = await fetch(`${h.base}${path}?v=junk`);
    assert.equal(res.status, 200);
    assert.equal(res.headers.get("etag"), `"${image.hash}"`);
    assert.equal((await res.arrayBuffer()).byteLength, 12);
  });

  test("304 on a matching If-None-Match (strong, weak, *); 200 once the image changes", async () => {
    image = makeImage(4, 3, 0x22);
    const etag = `"${image.hash}"`;
    for (const inm of [etag, `W/${etag}`, `"other", ${etag}`, "*"]) {
      const res = await rawRequest(`${h.base}${path}`, "GET", { "If-None-Match": inm });
      assert.equal(res.status, 304, inm);
      assert.equal(res.headers.etag, etag);
      assert.equal(res.body.length, 0);
    }
    image = makeImage(4, 3, 0x33);
    const res = await rawRequest(`${h.base}${path}`, "GET", { "If-None-Match": etag });
    assert.equal(res.status, 200);
    assert.equal(res.headers.etag, `"${image.hash}"`);
    assert.equal(res.body.length, 12);
  });

  test("HEAD: same headers, no body", async () => {
    image = makeImage(6, 5, 0x44);
    const res = await rawRequest(`${h.base}${path}`, "HEAD");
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
      const res = await fetch(`${h.base}${path}`, { method });
      assert.equal(res.status, 405, method);
      assert.equal(res.headers.get("allow"), "GET, HEAD");
      await res.arrayBuffer();
    }
  });
});

describe("POST to server-written widgets", () => {
  let h: Harness;
  before(async () => {
    h = await startHarness();
  });
  after(() => h.close());

  test("POST type weather or map is 400; POST to an existing weather or map widget is 400", async () => {
    h.store.update({
      wx: { type: "weather", page: "weather", value: "1" },
      mp: { type: "map", page: "map", width: 4, height: 3, src: "/api/map.gray?v=0123456789abcdef" },
      radar: {
        type: "map", page: "radar", width: 4, height: 3, src: "/api/radar.gray?v=0123456789abcdef",
        replaySrc: "/api/radar/replay.gray?v=0123456789abcdef", replayFrameMs: 1000, replayHoldMs: 2000,
      },
    });
    const v0 = h.store.getVersion();
    for (const type of ["weather", "map"]) {
      const res = await fetch(`${h.base}/api/tiles/new_${type}`, { method: "POST", body: JSON.stringify({ type, value: "1" }) });
      assert.equal(res.status, 400, type);
      assert.match((await json(res)).error, /type must be one of tile, line, bar, donut/);
    }
    for (const id of ["wx", "mp", "radar"]) {
      const res = await fetch(`${h.base}/api/tiles/${id}`, { method: "POST", body: JSON.stringify({ title: "hijack" }) });
      assert.equal(res.status, 400, id);
      assert.deepEqual(await json(res), { error: `widget ${id} is managed by the server` });
    }
    assert.equal(h.store.getVersion(), v0);
    assert.equal(h.store.hasWidget("new_weather"), false);
    assert.equal(h.store.getWidget("mp")!.title, "mp");
  });
});

describe("map, radar and replay off", () => {
  test("404 when the option is missing or returns off", async () => {
    const cases: [string, ServerOptions][] = [
      ["/api/map.gray", {}],
      ["/api/map.gray", { mapImage: () => "off" }],
      ["/api/radar.gray", {}],
      ["/api/radar.gray", { radarImage: () => "off" }],
      ["/api/radar/replay.gray", {}],
      ["/api/radar/replay.gray", { replay: () => "off" }],
    ];
    for (const [path, opts] of cases) {
      const h = await startHarness(opts);
      try {
        const res = await fetch(`${h.base}${path}`);
        assert.equal(res.status, 404, path);
        assert.deepEqual(await json(res), { error: "not found" });
      } finally {
        await h.close();
      }
    }
  });

  test("each image has its own option: a map image does not answer /api/radar.gray", async () => {
    const h = await startHarness({ mapImage: () => makeImage(4, 3, 0x11), radarImage: () => undefined });
    try {
      assert.equal((await fetch(`${h.base}/api/map.gray`)).status, 200);
      const res = await fetch(`${h.base}/api/radar.gray`);
      assert.equal(res.status, 503);
      assert.deepEqual(await json(res), { error: "radar not ready" });
    } finally {
      await h.close();
    }
  });
});

/** A strip of `count` frames of w × h, frame k filled with nibble k & 15 (odd w × h: last low nibble 0). */
function makeStrip(width: number, height: number, count: number): ReplayStrip {
  const frameBytes = Math.ceil((width * height) / 2);
  const body = Buffer.alloc(count * frameBytes);
  for (let k = 0; k < count; k++) {
    const n = k & 15;
    body.fill((n << 4) | n, k * frameBytes, (k + 1) * frameBytes);
    if ((width * height) % 2 === 1) body[(k + 1) * frameBytes - 1] = n << 4;
  }
  const hash = createHash("sha256").update(body).digest("hex").slice(0, 16);
  return { body, gzip: gzipSync(body), hash, count, width, height };
}

describe("GET /api/radar/replay.gray", () => {
  let h: Harness;
  let strip: ReplayStrip | undefined;
  before(async () => {
    h = await startHarness({ replay: () => strip });
  });
  after(() => h.close());
  const url = () => `${h.base}/api/radar/replay.gray`;

  test("503 with Retry-After: 30 while there is no strip", async () => {
    strip = undefined;
    const res = await fetch(url());
    assert.equal(res.status, 503);
    assert.equal(res.headers.get("retry-after"), "30");
    assert.deepEqual(await json(res), { error: "replay not ready" });
  });

  test("200 without Accept-Encoding: raw gray4 body with the protocol headers", async () => {
    strip = makeStrip(7, 5, 3); // odd w x h: 18 bytes per frame
    const res = await rawRequest(url(), "GET");
    assert.equal(res.status, 200);
    assert.equal(res.headers["content-type"], "application/octet-stream");
    assert.equal(res.headers["content-length"], String(3 * 18));
    assert.equal(res.headers.etag, `"${strip.hash}"`);
    assert.match(res.headers.etag!, /^"[0-9a-f]{16}"$/);
    assert.equal(res.headers["x-image-width"], "7");
    assert.equal(res.headers["x-image-height"], "5");
    assert.equal(res.headers["x-frame-count"], "3");
    assert.equal(res.headers["x-frame-format"], "gray4");
    assert.equal(res.headers["cache-control"], "no-cache");
    assert.equal(res.headers.vary, "Accept-Encoding");
    assert.equal(res.headers["content-encoding"], undefined);
    assert.ok(res.body.equals(strip.body));
  });

  test("gzip only when Accept-Encoding contains gzip; gunzip gives the raw body", async () => {
    strip = makeStrip(40, 30, 4);
    for (const ae of ["gzip", "deflate, gzip;q=1.0, br", "x-gzip-ish gzip"]) {
      const res = await rawRequest(url(), "GET", { "Accept-Encoding": ae });
      assert.equal(res.status, 200, ae);
      assert.equal(res.headers["content-encoding"], "gzip", ae);
      assert.equal(res.headers["content-length"], String(strip.gzip.length), ae);
      assert.equal(res.headers.vary, "Accept-Encoding");
      assert.equal(res.headers.etag, `"${strip.hash}"`);
      assert.ok(gunzipSync(res.body).equals(strip.body), ae);
    }
    for (const ae of ["deflate, br", "identity", "gzipped"]) {
      const res = await rawRequest(url(), "GET", { "Accept-Encoding": ae });
      assert.equal(res.headers["content-encoding"], undefined, ae);
      assert.equal(res.headers["content-length"], String(4 * 600), ae);
      assert.ok(res.body.equals(strip.body), ae);
    }
  });

  test("the query is ignored: ?v=junk still returns the current strip", async () => {
    strip = makeStrip(4, 3, 2);
    const res = await fetch(`${url()}?v=junk`);
    assert.equal(res.status, 200);
    assert.equal(res.headers.get("etag"), `"${strip.hash}"`);
  });

  test("304 on a matching If-None-Match (strong, weak, *); 200 once the strip changes", async () => {
    strip = makeStrip(4, 3, 2);
    const etag = `"${strip.hash}"`;
    for (const inm of [etag, `W/${etag}`, `"other", ${etag}`, "*"]) {
      const res = await rawRequest(url(), "GET", { "If-None-Match": inm, "Accept-Encoding": "gzip" });
      assert.equal(res.status, 304, inm);
      assert.equal(res.headers.etag, etag);
      assert.equal(res.body.length, 0);
    }
    strip = makeStrip(4, 3, 3);
    const res = await rawRequest(url(), "GET", { "If-None-Match": etag });
    assert.equal(res.status, 200);
    assert.equal(res.headers.etag, `"${strip.hash}"`);
    assert.equal(res.body.length, 18);
  });

  test("HEAD: same headers, no body (raw and gzip)", async () => {
    strip = makeStrip(6, 5, 2);
    let res = await rawRequest(url(), "HEAD");
    assert.equal(res.status, 200);
    assert.equal(res.headers["content-length"], "30");
    assert.equal(res.headers["x-frame-count"], "2");
    assert.equal(res.headers["x-frame-format"], "gray4");
    assert.equal(res.headers.etag, `"${strip.hash}"`);
    assert.equal(res.body.length, 0);
    res = await rawRequest(url(), "HEAD", { "Accept-Encoding": "gzip" });
    assert.equal(res.headers["content-encoding"], "gzip");
    assert.equal(res.headers["content-length"], String(strip.gzip.length));
    assert.equal(res.body.length, 0);
  });

  test("a strip with a wrong size or frame count is not served (503)", async () => {
    const good = makeStrip(4, 3, 2);
    for (const bad of [
      { ...good, body: good.body.subarray(1) },
      { ...makeStrip(4, 3, 1) },
      { ...makeStrip(2, 1, 25) },
    ]) {
      strip = bad;
      const res = await fetch(url());
      assert.equal(res.status, 503);
      assert.deepEqual(await json(res), { error: "replay not ready" });
    }
  });

  test("other methods: 405 with Allow: GET, HEAD", async () => {
    for (const method of ["POST", "PUT", "DELETE"]) {
      const res = await fetch(url(), { method });
      assert.equal(res.status, 405, method);
      assert.equal(res.headers.get("allow"), "GET, HEAD");
      await res.arrayBuffer();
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
      h = await startHarness({ apiToken: token });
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

describe("GET /api/state?page= (per-page ETag)", () => {
  let store: Store;
  let server: http.Server;
  let base: string;
  before(async () => {
    store = new Store({
      title: "T",
      initialVersion: 500,
      pages: [
        { id: "overview", title: "Overview", refreshSec: 60 },
        { id: "weather", title: "Weather", refreshSec: 900 },
      ],
    });
    store.update({ cpu: { page: "overview", value: "1" }, temp: { page: "weather", value: "5" } });
    server = createServer(store, {});
    await new Promise<void>((r) => server.listen(0, "127.0.0.1", r));
    base = `http://127.0.0.1:${(server.address() as { port: number }).port}`;
  });
  after(
    () =>
      new Promise<void>((r) => {
        server.closeAllConnections();
        server.close(() => r());
      }),
  );

  const get = (query: string, inm?: string, method = "GET") =>
    fetch(`${base}/api/state${query}`, { method, headers: inm ? { "If-None-Match": inm } : {} });

  test("200 with the full document and the page tag; refreshSec in pages", async () => {
    const res = await get("?page=weather");
    assert.equal(res.status, 200);
    assert.equal(res.headers.get("etag"), `"weather.${store.getVersion()}"`);
    const body = await json(res);
    assert.deepEqual(body, store.getState());
    assert.deepEqual(body.pages.map((p: { refreshSec?: number }) => p.refreshSec), [60, 900]);
  });

  test("304 while other pages change, 200 with a new tag when the page changes", async () => {
    const first = await get("?page=weather");
    const etag = first.headers.get("etag")!;
    await first.arrayBuffer();

    store.setTile("cpu", { value: "2" });
    store.setTile("cpu", { value: "3" });
    const notModified = await get("?page=weather", etag);
    assert.equal(notModified.status, 304);
    assert.equal(notModified.headers.get("etag"), etag);
    assert.equal((await notModified.arrayBuffer()).byteLength, 0);
    assert.equal((await get("?page=weather", `W/${etag}`)).status, 304);
    // the global tag and the overview tag did change
    const ov = await get("?page=overview", `"overview.${store.getVersion() - 1}"`);
    assert.equal(ov.status, 200);
    assert.equal(ov.headers.get("etag"), `"overview.${store.getVersion()}"`);
    await ov.arrayBuffer();

    store.setTile("temp", { value: "6" });
    const changed = await get("?page=weather", etag);
    assert.equal(changed.status, 200);
    const newTag = changed.headers.get("etag")!;
    assert.equal(newTag, `"weather.${store.getVersion()}"`);
    assert.notEqual(newTag, etag);
    assert.equal((await json(changed)).pages[1].widgets[0].value, "6");
    assert.equal((await get("?page=weather", newTag)).status, 304);
  });

  test("a new page changes every page tag", async () => {
    const res = await get("?page=weather");
    const etag = res.headers.get("etag")!;
    await res.arrayBuffer();
    store.setTile("extra", { page: "extra", value: "1" });
    const after = await get("?page=weather", etag);
    assert.equal(after.status, 200);
    await after.arrayBuffer();
  });

  test("unknown page or no page: global version tag", async () => {
    const global = `"${store.getVersion()}"`;
    for (const q of ["?page=nope", "", "?page=", "?other=1"]) {
      const res = await get(q);
      assert.equal(res.status, 200, q);
      assert.equal(res.headers.get("etag"), global, q);
      await res.arrayBuffer();
      assert.equal((await get(q, global)).status, 304, q);
    }
    // a page tag does not match the global tag
    assert.equal((await get("", `"weather.${store.getVersion()}"`)).status, 200);
  });

  test("HEAD with ?page=: same headers, no body; 304 on a match", async () => {
    const res = await get("?page=weather", undefined, "HEAD");
    assert.equal(res.status, 200);
    const etag = res.headers.get("etag")!;
    assert.equal(etag, `"${store.getPageTag("weather")}"`);
    assert.equal(Number(res.headers.get("content-length")), store.getStateJson().length);
    assert.equal((await res.arrayBuffer()).byteLength, 0);
    store.setTile("cpu", { value: "9" });
    assert.equal((await get("?page=weather", etag, "HEAD")).status, 304);
  });

  test("/api/events is gone", async () => {
    assert.equal((await fetch(`${base}/api/events`)).status, 404);
  });
});
