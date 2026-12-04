import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import sharp from "sharp";
import { CITIES } from "../src/cities.js";
import {
  classifyClouds,
  classifyRadar,
  composeMap,
  escapeXml,
  formatHhmm,
  gridCloudMask,
  HEAVY,
  LEVEL,
  NONE,
  PATTERN,
  patternInk,
  isSnowPink,
  RADAR_ECHO_MIN_ALPHA,
  RADAR_PALETTE,
  RADAR_RAIN,
  RADAR_SNOW_SEEN,
  RAIN,
  snowFallback,
  SNOW,
  SWATCH,
  syntheticLayers,
} from "../src/mapcompose.js";
import { fitBbox, LEGEND_HEIGHT, toPx } from "../src/mapgeo.js";
import {
  cloudSlotFor,
  EUMETVIEW_CAPS_URL,
  fetchClouds,
  fetchGrid,
  fetchRadar,
  fetchRadarFrame,
  fetchRadarIndex,
  RADAR_TILE_OPTS,
  type FetchFn,
  type GridData,
  gridUrl,
  LayerCache,
  latestCloudTime,
  parseGrid,
  USER_AGENT,
} from "../src/mapsources.js";

const BBOX = [21.1, 49.0, 23.6, 50.8] as const;
const W = 734;
const H = 864;
const MH = H - LEGEND_HEIGHT;
const FITTED = fitBbox(BBOX, W, MH);
const fixture = (name: string) => readFileSync(new URL(`../fixtures/${name}`, import.meta.url));

function rgbaOf(hexes: readonly string[]): Uint8Array {
  const out = new Uint8Array(hexes.length * 4);
  hexes.forEach((h, i) => {
    const v = parseInt(h, 16);
    out.set([(v >>> 24) & 255, (v >>> 16) & 255, (v >>> 8) & 255, v & 255], i * 4);
  });
  return out;
}

/** A fetch that answers only the given URLs (exact or by predicate) and throws on anything else. */
function fakeFetch(routes: [match: (url: string) => boolean, reply: () => Response][], seen: string[] = []): FetchFn {
  return (async (input: string | URL | Request, init?: RequestInit) => {
    const url = String(input);
    seen.push(url);
    assert.equal(new Headers(init?.headers).get("user-agent"), USER_AGENT);
    assert.ok(init?.signal instanceof AbortSignal);
    for (const [match, reply] of routes) if (match(url)) return reply();
    throw new Error(`unexpected fetch: ${url}`);
  }) as FetchFn;
}

const png = (buf: Buffer) => () => new Response(new Uint8Array(buf), { headers: { "content-type": "image/png" } });
const json = (buf: Buffer) => () => new Response(new Uint8Array(buf), { headers: { "content-type": "application/json" } });

// ------------------------------------------------------------- classify

test("each radar palette colour maps to its class", () => {
  const rain = classifyRadar(rgbaOf(RADAR_RAIN.colors));
  RADAR_RAIN.colors.forEach((_, i) => {
    const dbz = RADAR_RAIN.from + i;
    assert.equal(rain[i], dbz < 15 ? NONE : dbz < 35 ? RAIN : HEAVY, `rain ${dbz} dBZ`);
  });
});

test("snow pink seen on real tiles is snow, by hue, down to the rain echo alpha", () => {
  assert.equal(RADAR_ECHO_MIN_ALPHA, 0xbf); // just above the 14 dBZ rain entry (alpha 0xbe)
  // The exact RGBA values seen on RainViewer tiles (scheme 2, 0_1) at -0.3 °C, 2026-12-04.
  const seen = [
    [255, 192, 211, 216],
    [255, 189, 209, 229],
    [255, 207, 221, 165],
    [255, 163, 191, 255],
  ];
  assert.deepEqual([...classifyRadar(Uint8Array.from(seen.flat()))], [SNOW, SNOW, NONE, SNOW]);
  assert.deepEqual([...classifyRadar(rgbaOf(RADAR_SNOW_SEEN))], [NONE, SNOW, SNOW, SNOW]);
  for (const [r, g, b] of seen) {
    assert.ok(isSnowPink(r!, g!, b!), `${r},${g},${b}`);
    // pink is snow from RADAR_ECHO_MIN_ALPHA up, none below
    assert.deepEqual([...classifyRadar(Uint8Array.from([r!, g!, b!, RADAR_ECHO_MIN_ALPHA, r!, g!, b!, RADAR_ECHO_MIN_ALPHA - 1]))], [SNOW, NONE]);
  }
  // Without alpha (3 channels) the pink is opaque snow.
  assert.deepEqual([...classifyRadar(Uint8Array.from([255, 163, 191]), 3)], [SNOW]);
});

test("no rain palette colour is taken for snow pink, at any alpha", () => {
  for (const p of RADAR_PALETTE) assert.ok(!isSnowPink(p.r, p.g, p.b), `${p.r},${p.g},${p.b}`);
  // The opaque magentas (55..64 dBZ) stay heavy rain; the yellows/reds too; white is heavy rain (65..74 dBZ).
  const heavy = RADAR_RAIN.colors.slice(35 - RADAR_RAIN.from);
  assert.ok(classifyRadar(rgbaOf(heavy)).every((c) => c === HEAVY));
  // Faded rain colours keep the class they had by nearest match.
  assert.deepEqual([...classifyRadar(rgbaOf(["00a3e0a0", "ffaaffa0", "ffee00a0", "63615914"]))], [RAIN, HEAVY, HEAVY, NONE]);
  // Other hues are not pink: cyan, blue, yellow, gray, white, magenta with blue = red.
  for (const [r, g, b] of [[136, 221, 238], [0, 66, 255], [255, 238, 0], [200, 200, 200], [255, 255, 255], [255, 78, 255], [193, 0, 0]])
    assert.ok(!isSnowPink(r!, g!, b!), `${r},${g},${b}`);
});

test("alpha 0 is none whatever the colour; near colours match", () => {
  assert.deepEqual([...classifyRadar(rgbaOf(["00000000", "ffee0000", "ffa3bf00"]))], [NONE, NONE, NONE]);
  // Off by a few units from a rain / heavy entry / a seen snow pink.
  assert.deepEqual([...classifyRadar(rgbaOf(["02a1e2ff", "fdec02ff", "fda5c0fc"]))], [RAIN, HEAVY, SNOW]);
});

test("the synthetic radar tiles hold rain, heavy rain, snow and a faint rim that is none", async () => {
  // Class counts [none, rain, heavy, snow] per tile, as scripts/make-fixtures.ts draws them.
  const expected: Record<string, number[]> = {
    "71-42": [222140, 37887, 2117, 0],
    "72-42": [237354, 22765, 0, 2025],
    "71-43": [217718, 35923, 8503, 0],
    "72-43": [243705, 5226, 0, 13213],
  };
  for (const [xy, counts] of Object.entries(expected)) {
    const { data, info } = await sharp(fixture(`radar-7-${xy}.png`)).ensureAlpha().raw().toBuffer({ resolveWithObject: true });
    assert.deepEqual([info.width, info.height, info.channels], [512, 512, 4], xy);
    const n = [0, 0, 0, 0];
    for (const c of classifyRadar(data)) n[c]++;
    assert.deepEqual(n, counts, `classes of ${xy}`);
    // the faint rim (alpha below the echo threshold) exists and is all none
    let faint = 0;
    const cls = classifyRadar(data);
    for (let i = 0; i < cls.length; i++) {
      const a = data[i * 4 + 3];
      if (a > 0 && a < RADAR_ECHO_MIN_ALPHA) {
        faint++;
        assert.equal(cls[i], NONE, `${xy} faint pixel ${i}`);
      }
    }
    assert.ok(faint > 10000, `${xy} faint ${faint}`);
  }
});

test("clouds: white is cloud, green land and blue water are clear", async () => {
  assert.deepEqual([...classifyClouds(rgbaOf(["ffffffff", "fffcffff", "dff7dfff", "00c000ff", "58d557ff", "0000ffff", "ffffff00"]))], [1, 1, 1, 0, 0, 0, 0]);
  const { data, info } = await sharp(fixture("clouds-clm.png")).ensureAlpha().raw().toBuffer({ resolveWithObject: true });
  const mask = classifyClouds(data);
  const cloud = mask.reduce((a, v) => a + v, 0);
  // The synthetic fixture (scripts/make-fixtures.ts): 4 white blobs with blended edges over green land and a blue lake.
  assert.deepEqual([info.width, info.height], [734, 760]);
  assert.equal(mask.length, info.width * info.height);
  assert.equal(cloud, 204796);
  const at = (x: number, y: number) => mask[y * info.width + x];
  assert.equal(at(470, 590), 1); // blob over Krosno and Sanok
  assert.equal(at(0, 0), 0); // land
  assert.equal(at(250, 470), 0); // lake
  assert.deepEqual([...data.subarray((470 * info.width + 250) * 4, (470 * info.width + 250) * 4 + 4)], [0, 0, 255, 255]);
  // edge blends fall on both sides of the threshold
  let blendCloud = 0;
  let blendClear = 0;
  for (let i = 0; i < mask.length; i++) {
    const r = data[i * 4];
    if (r > 0 && r < 255) mask[i] ? blendCloud++ : blendClear++;
  }
  assert.ok(blendCloud > 100 && blendClear > 100, `blends ${blendCloud} / ${blendClear}`);
});

// ------------------------------------------------------------- grid

function uniformGrid(over: Partial<GridData["cells"][number]> = {}, at?: (i: number) => Partial<GridData["cells"][number]>): GridData {
  const g = parseGrid(JSON.parse(fixture("open-meteo-grid.json").toString("utf8")), BBOX).data;
  g.cells = g.cells.map((c, i) => ({ ...c, temperature: 5, precipitation: 0, rain: 0, snowfall: 0, cloudCover: 0, ...over, ...at?.(i) }));
  return g;
}

test("snow fallback: radar rain under a snowy cell becomes snow", () => {
  const w = 60;
  const h = 62;
  const f = fitBbox(BBOX, w, h);
  const classes = new Uint8Array(w * h).fill(RAIN);
  // Rain everywhere, cold + precipitating grid: all snow.
  assert.equal(snowFallback(classes.slice(), uniformGrid({ temperature: 0.5, precipitation: 0.2 }), f, w, h), w * h);
  // Cold but dry: stays rain.
  assert.equal(snowFallback(classes.slice(), uniformGrid({ temperature: -3 }), f, w, h), 0);
  // Snowfall only in the south-west cell: some, not all.
  const sw = snowFallback(classes.slice(), uniformGrid({}, (i) => (i === 0 ? { snowfall: 0.3 } : {})), f, w, h);
  assert.ok(sw > 0 && sw < w * h / 4, `sw ${sw}`);
});

test("snow fallback: no radar snow but grid snowfall paints the snowy cells", () => {
  const w = 60;
  const h = 62;
  const f = fitBbox(BBOX, w, h);
  const grid = uniformGrid({}, (i) => (i === 0 ? { snowfall: 0.3 } : {}));
  const none = new Uint8Array(w * h);
  const n = snowFallback(none, grid, f, w, h);
  assert.ok(n > 0);
  assert.equal(none[(h - 1) * w], SNOW); // bottom-left = south-west
  assert.equal(none[w - 1], NONE);
  // With radar snow somewhere, the grid does not paint dry pixels.
  const some = new Uint8Array(w * h);
  some[w - 1] = SNOW;
  assert.equal(snowFallback(some, grid, f, w, h), 1);
});

test("grid cloud mask interpolates cloud_cover", () => {
  assert.ok(gridCloudMask(uniformGrid({ cloudCover: 100 }), FITTED, 40, 40).every((v) => v === 1));
  assert.ok(gridCloudMask(uniformGrid({ cloudCover: 10 }), FITTED, 40, 40).every((v) => v === 0));
  const half = gridCloudMask(uniformGrid({}, (i) => ({ cloudCover: i % 6 < 3 ? 100 : 0 })), FITTED, 40, 40);
  assert.equal(half[20 * 40 + 2], 1);
  assert.equal(half[20 * 40 + 37], 0);
});

// ------------------------------------------------------------- compose

test("escapeXml", () => {
  assert.equal(escapeXml("a & b < c > d"), "a &amp; b &lt; c &gt; d");
});

test("synthetic compose: size, 16 grays, snow stars, city dot, legend, hash", async () => {
  const syn = syntheticLayers(FITTED, W, MH);
  const logs: string[] = [];
  const img = await composeMap({
    width: W,
    height: H,
    fitted: FITTED,
    radar: syn.radar,
    clouds: syn.clouds,
    times: { radar: syn.times.radar, clouds: syn.times.clouds, model: null },
    title: "Podkarpackie & <test>",
    log: (m) => logs.push(m),
  });
  assert.equal(img.width, W);
  assert.equal(img.height, H);
  assert.equal(img.pixels.length, W * H);
  assert.ok(img.pixels.every((v) => v % 17 === 0));
  assert.equal(img.hash, createHash("sha256").update(img.pixels).digest("hex").slice(0, 16));
  assert.match(img.hash, /^[0-9a-f]{16}$/);
  assert.ok(img.snowPixels > 1000);
  assert.deepEqual(logs, [`map: ${img.snowPixels} snow pixels`]);

  // Snow stars (in image coordinates) over the cloud gray at the centre of the snow blob (Bieszczady), clear of labels.
  const [ex, ey] = toPx(22.35, 49.3, FITTED, W, MH).map(Math.round);
  let ink = 0;
  for (let y = ey - 12; y <= ey + 12; y++) {
    for (let x = ex - 12; x <= ex + 12; x++) {
      const want = patternInk(SNOW, x, y) ? 0 : LEVEL.cloud * 17;
      assert.equal(img.pixels[y * W + x], want, `snow at ${x},${y}`);
      if (want === 0) ink++;
    }
  }
  assert.ok(ink > 0);
  // Every city dot centre is black.
  for (const c of CITIES) {
    const [x, y] = toPx(c.lon, c.lat, FITTED, W, MH).map(Math.floor);
    assert.equal(img.pixels[y * W + x], 0, c.name);
  }
  // A clear pixel is white, and the legend swatches have their grays.
  assert.equal(img.pixels[200 * W + 650], 255);
  // Swatch interiors show the map patterns in swatch-local coordinates.
  const swatchInk = (k: number) => {
    const sx = Math.round(12 + (k * (W - 24)) / 4);
    const sy = MH + SWATCH.top;
    let n = 0;
    for (let y = 1; y < SWATCH.h - 1; y++) {
      for (let x = 1; x < SWATCH.w - 1; x++) {
        const v = img.pixels[(sy + y) * W + sx + x];
        const cls = [NONE, RAIN, HEAVY, SNOW][k];
        assert.equal(v, patternInk(cls, x, y) ? 0 : k === 0 ? LEVEL.cloud * 17 : 255, `swatch ${k} at ${x},${y}`);
        if (v === 0) n++;
      }
    }
    return n;
  };
  const inks = [0, 1, 2, 3].map(swatchInk);
  assert.equal(inks[0], 0);
  assert.ok(inks[2] > inks[1] && inks[1] > inks[3] && inks[3] > 0, `swatch ink ${inks}`);
  // Legend separator line.
  assert.equal(img.pixels[MH * W + 300], 0);

  // Deterministic.
  const again = await composeMap({
    width: W,
    height: H,
    fitted: FITTED,
    radar: syn.radar,
    clouds: syn.clouds,
    times: { radar: syn.times.radar, clouds: syn.times.clouds, model: null },
    title: "Podkarpackie & <test>",
  });
  assert.equal(again.hash, img.hash);
});

test("patterns: rain /, heavy crosshatch darker than rain, snow stars; anchored to image coordinates", () => {
  const S = 72; // common multiple of all periods
  const count = (cls: number, ox = 0, oy = 0) => {
    let n = 0;
    for (let y = 0; y < S; y++) for (let x = 0; x < S; x++) if (patternInk(cls, ox + x, oy + y)) n++;
    return n;
  };
  assert.equal(count(NONE), 0);
  const rain = count(RAIN);
  const heavy = count(HEAVY);
  const snow = count(SNOW);
  assert.equal(rain, (S * S * PATTERN.lineWidth) / PATTERN.rain);
  assert.ok(heavy > 1.6 * rain, `heavy ${heavy} vs rain ${rain}`);
  assert.ok(snow > 0 && snow < rain / 2, `snow ${snow}`);
  // Periodic in image coordinates, so neighbouring areas line up and builds repeat.
  assert.equal(count(RAIN, S, 2 * S), rain);
  assert.equal(count(SNOW, 3 * S, S), snow);
  // Rain is "/" (bottom-left to top-right), and never "\".
  assert.ok(patternInk(RAIN, 0, 0) && patternInk(RAIN, 1, -1) && patternInk(RAIN, 5, -5));
  assert.ok(!patternInk(RAIN, 3, 3) && !patternInk(RAIN, 2, 2));
  // Heavy rain has both directions.
  assert.ok(patternInk(HEAVY, 3, -3) && patternInk(HEAVY, 3, 3) && patternInk(HEAVY, 7, 7) && patternInk(HEAVY, 7, -7));
  // A snow star: centre, 4 arms, 4 diagonals, blank between them; the next row is shifted by half a cell.
  const c = Math.floor(PATTERN.snow / 2);
  for (const [dx, dy] of [[0, 0], [4, 0], [-4, 0], [0, 4], [0, -4], [3, 3], [-3, 3], [3, -3], [-3, -3]]) {
    assert.ok(patternInk(SNOW, c + dx, c + dy), `star ${dx},${dy}`);
  }
  for (const [dx, dy] of [[2, 1], [1, 2], [5, 0], [4, 4]]) assert.ok(!patternInk(SNOW, c + dx, c + dy), `gap ${dx},${dy}`);
  assert.ok(!patternInk(SNOW, c, c + PATTERN.snow));
  assert.ok(patternInk(SNOW, c + c, c + PATTERN.snow));
});

test("compose: rain/heavy/snow areas get their patterns over the cloud gray, deterministically", async () => {
  const w = 240;
  const h = 300;
  const mh = h - LEGEND_HEIGHT;
  const fitted = fitBbox(BBOX, w, mh);
  const radar = new Uint8Array(w * mh);
  const clouds = new Uint8Array(w * mh).fill(1);
  for (let y = 0; y < mh; y++) for (let x = 0; x < w; x++) radar[y * w + x] = [NONE, RAIN, HEAVY, SNOW][Math.floor(x / 60)];
  const img = await composeMap({ width: w, height: h, fitted, radar, clouds, cities: [], outline: [], title: "", times: { radar: null, clouds: null, model: null } });
  for (let k = 0; k < 4; k++) {
    const cls = [NONE, RAIN, HEAVY, SNOW][k];
    for (let y = 60; y < 150; y++) {
      for (let x = k * 60; x < k * 60 + 60; x++) {
        assert.equal(img.pixels[y * w + x], patternInk(cls, x, y) ? 0 : LEVEL.cloud * 17, `class ${cls} at ${x},${y}`);
      }
    }
  }
  // Same inputs, same pixels and hash.
  const again = await composeMap({ width: w, height: h, fitted, radar, clouds, cities: [], outline: [], title: "", times: { radar: null, clouds: null, model: null } });
  assert.equal(again.hash, img.hash);
});

test("compose with no layers is a white map with an outline; wrong layer size throws", async () => {
  const img = await composeMap({ width: 200, height: 300, fitted: fitBbox(BBOX, 200, 196), times: { radar: null, clouds: null, model: null } });
  assert.equal(img.pixels.length, 200 * 300);
  assert.equal(img.snowPixels, 0);
  assert.ok(img.pixels.some((v) => v === 0));
  await assert.rejects(
    composeMap({ width: 200, height: 300, fitted: FITTED, radar: new Uint8Array(5), times: { radar: null, clouds: null, model: null } }),
    /radar layer/,
  );
});

test("an unknown time zone does not make composeMap or formatHhmm throw (UTC is used)", async () => {
  const at = new Date("2026-12-04T09:30:00Z");
  assert.equal(formatHhmm(at, "Europe/Warsaw"), "10:30");
  assert.equal(formatHhmm(at, "Europe/Warsw"), "09:30");
  const img = await composeMap({
    width: 200,
    height: 304,
    fitted: fitBbox(BBOX, 200, 200),
    times: { radar: at, clouds: at, model: at },
    timeZone: "Europe/Warsw",
  });
  assert.equal(img.pixels.length, 200 * 304);
});

// ------------------------------------------------------------- sources (fake fetch)

const INDEX_URL = "https://api.rainviewer.com/public/weather-maps.json";
const TILE = (x: number, y: number) => `https://tilecache.rainviewer.com/v2/radar/synthetic004/512/7/${x}/${y}/2/0_1.png`;

test("fetchRadar reads the index, stitches the four z7 tiles and cuts the map area", async () => {
  const seen: string[] = [];
  const routes: [(u: string) => boolean, () => Response][] = [[(u) => u === INDEX_URL, json(fixture("rainviewer-index.json"))]];
  for (const [x, y] of [[71, 42], [72, 42], [71, 43], [72, 43]]) routes.push([(u) => u === TILE(x, y), png(fixture(`radar-7-${x}-${y}.png`))]);
  const r = await fetchRadar(FITTED, W, MH, fakeFetch(routes, seen));
  assert.deepEqual(seen, [INDEX_URL, TILE(71, 42), TILE(72, 42), TILE(71, 43), TILE(72, 43)]);
  assert.equal(r.time.toISOString(), "2026-12-04T09:20:00.000Z"); // the newest of the 4 frames
  assert.equal(r.data.rgba.length, W * MH * 4);
  const cls = classifyRadar(r.data.rgba);
  const n = [0, 0, 0, 0];
  for (const c of cls) n[c]++;
  assert.deepEqual(n, [408302, 101028, 19016, 29494]); // none, rain, heavy, snow
  // Each cell lands where its tile is in the mosaic (the map area is about x 239..730, y 494..1003 of it).
  const at = (x: number, y: number) => cls[y * W + x];
  assert.equal(at(0, 0), NONE); // north-west corner
  assert.equal(at(W - 1, MH - 1), NONE); // south-east corner
  assert.equal(at(240, 9), RAIN); // 71/42: only its bottom strip is in the map
  assert.equal(at(210, 326), HEAVY); // 71/43: heavy core ...
  assert.equal(at(330, 326), RAIN); // ... in a rain cell
  assert.equal(at(557, 520), SNOW); // 72/43: snow cell
  assert.equal(at(587, 146), RAIN); // 72/43: small rain cell
});

test("fetchRadar fails on an index without frames, and on a tile error", async () => {
  const empty = Buffer.from(JSON.stringify({ host: "https://x", radar: { past: [] } }));
  await assert.rejects(fetchRadar(FITTED, W, MH, fakeFetch([[(u) => u === INDEX_URL, json(empty)]])), /no radar frame/);
  await assert.rejects(
    fetchRadar(FITTED, W, MH, fakeFetch([
      [(u) => u === INDEX_URL, json(fixture("rainviewer-index.json"))],
      [(u) => u.startsWith("https://tilecache."), () => new Response("no", { status: 503 })],
    ])),
    /HTTP 503/,
  );
});

test("fetchRadarIndex: all past frames oldest first; fetchRadarFrame builds the same tile URLs", async () => {
  const seen: string[] = [];
  // the index given newest first comes back oldest first
  const idx = JSON.parse(fixture("rainviewer-index.json").toString("utf8")) as { radar: { past: unknown[] } };
  idx.radar.past.reverse();
  const r = await fetchRadarIndex(fakeFetch([[(u) => u === INDEX_URL, json(Buffer.from(JSON.stringify(idx)))]], seen));
  assert.deepEqual(seen, [INDEX_URL]);
  assert.equal(r.host, "https://tilecache.rainviewer.com");
  assert.deepEqual(
    r.frames.map((f) => [f.time.toISOString(), f.path]),
    [
      ["2026-12-04T08:50:00.000Z", "/v2/radar/synthetic001"],
      ["2026-12-04T09:00:00.000Z", "/v2/radar/synthetic002"],
      ["2026-12-04T09:10:00.000Z", "/v2/radar/synthetic003"],
      ["2026-12-04T09:20:00.000Z", "/v2/radar/synthetic004"],
    ],
  );
  assert.equal(RADAR_TILE_OPTS, "0_1");
  const tiles: string[] = [];
  const routes: [(u: string) => boolean, () => Response][] = [];
  for (const [x, y] of [[71, 42], [72, 42], [71, 43], [72, 43]]) routes.push([(u) => u === TILE(x, y), png(fixture(`radar-7-${x}-${y}.png`))]);
  const img = await fetchRadarFrame(r.host, r.frames[3]!.path, FITTED, W, MH, fakeFetch(routes, tiles));
  assert.deepEqual(tiles, [TILE(71, 42), TILE(72, 42), TILE(71, 43), TILE(72, 43)]);
  assert.deepEqual([img.width, img.height, img.rgba.length], [W, MH, W * MH * 4]);
  // an index whose entries are all unusable has no frame
  const bad = Buffer.from(JSON.stringify({ host: "https://x", radar: { past: [{ time: "x", path: "/p" }, { time: 1 }] } }));
  await assert.rejects(fetchRadarIndex(fakeFetch([[(u) => u === INDEX_URL, json(bad)]])), /no radar frame/);
});

test("cloudSlotFor floors to 15 min and is capped at the latest slot", () => {
  const latest = "2026-12-04T09:15:00.000Z";
  assert.equal(cloudSlotFor(new Date("2026-12-04T08:50:00Z"), latest), "2026-12-04T08:45:00.000Z");
  assert.equal(cloudSlotFor(new Date("2026-12-04T09:00:00Z"), latest), "2026-12-04T09:00:00.000Z");
  assert.equal(cloudSlotFor(new Date("2026-12-04T09:14:59Z"), latest), "2026-12-04T09:00:00.000Z");
  assert.equal(cloudSlotFor(new Date("2026-12-04T09:20:00Z"), latest), latest);
  assert.equal(cloudSlotFor(new Date("2026-12-04T10:40:00Z"), latest), latest);
  // a latest off the 15-min grid caps at its own slot
  assert.equal(cloudSlotFor(new Date("2026-12-04T10:40:00Z"), "2026-12-04T09:20:00Z"), latest);
  assert.equal(cloudSlotFor(new Date("2026-12-04T10:40:00Z"), "garbage"), "2026-12-04T10:30:00.000Z");
});

const xmlReply = (body: string | Buffer) => () =>
  new Response(typeof body === "string" ? body : new Uint8Array(body), { headers: { "content-type": "text/xml" } });

test("latestCloudTime: the end of the time interval of msg_fes:clm (synthetic capabilities)", () => {
  // the fixture's next layer has a later time, which is not taken
  assert.equal(latestCloudTime(fixture("eumetview-clm-capabilities.xml").toString("utf8")), "2026-12-04T09:15:00.000Z");
  const layer = (name: string, dim: string) =>
    `<Layer><Layer queryable="1"><Name>${name}</Name>${dim}</Layer><Layer><Name>msg_iodc:clm</Name>` +
    `<Dimension name="time" units="ISO8601">2030-01-01T00:00:00Z</Dimension></Layer></Layer>`;
  // the full server document names it msg_fes:clm; a list of values and intervals
  assert.equal(
    latestCloudTime(layer("msg_fes:clm", '<Dimension name="time" units="ISO8601">2026-12-04T09:00:00Z,2026-12-04T09:15:00Z/2026-12-04T09:45:00Z/PT15M</Dimension>')),
    "2026-12-04T09:45:00Z",
  );
  // no usable value: the default attribute
  assert.equal(latestCloudTime(layer("clm", '<Dimension name="time" default="2026-12-04T09:30:00Z"> </Dimension>')), "2026-12-04T09:30:00Z");
  // the time dimension of the next layer is not taken
  assert.throws(() => latestCloudTime(layer("clm", "")), /no time dimension/);
  assert.throws(() => latestCloudTime("<WMS_Capabilities/>"), /no layer msg_fes:clm/);
});

test("fetchClouds asks GetMap for the fitted box at the slot time from the capabilities", async () => {
  const seen: string[] = [];
  const at = new Date("2026-12-04T09:40:00Z");
  const r = await fetchClouds(
    FITTED,
    W,
    MH,
    fakeFetch(
      [
        [(u) => u === EUMETVIEW_CAPS_URL, xmlReply(fixture("eumetview-clm-capabilities.xml"))],
        [(u) => u.startsWith("https://view.eumetsat.int/geoserver/wms?"), png(fixture("clouds-clm.png"))],
      ],
      seen,
    ),
    () => at,
  );
  assert.deepEqual(seen.length, 2);
  assert.equal(seen[0], EUMETVIEW_CAPS_URL);
  const q = new URL(seen[1]).searchParams;
  assert.equal(q.get("request"), "GetMap");
  assert.equal(q.get("layers"), "msg_fes:clm");
  assert.equal(q.get("crs"), "EPSG:3857");
  assert.equal(q.get("width"), String(W));
  assert.equal(q.get("height"), String(MH));
  assert.equal(q.get("time"), "2026-12-04T09:15:00.000Z");
  const bbox = q.get("bbox")!.split(",").map(Number);
  assert.ok(Math.abs(bbox[0] - FITTED.minX) < 1 && Math.abs(bbox[3] - FITTED.maxY) < 1);
  assert.equal(r.time.toISOString(), "2026-12-04T09:15:00.000Z");
  assert.equal(r.warning, undefined);
  assert.equal(r.data.rgba.length, W * MH * 4);
});

test("fetchClouds without capabilities: no TIME, the fetch time and a warning; a WMS error is rejected", async () => {
  const seen: string[] = [];
  const at = new Date("2026-12-04T09:40:00Z");
  const r = await fetchClouds(
    FITTED,
    W,
    MH,
    fakeFetch(
      [
        [(u) => u === EUMETVIEW_CAPS_URL, () => new Response("busy", { status: 503 })],
        [(u) => u.startsWith("https://view.eumetsat.int/geoserver/wms?"), png(fixture("clouds-clm.png"))],
      ],
      seen,
    ),
    () => at,
  );
  assert.equal(new URL(seen[1]).searchParams.get("time"), null);
  assert.equal(r.time, at);
  assert.match(r.warning ?? "", /^clouds time unknown \(HTTP 503 from view\.eumetsat\.int\)$/);
  // capabilities without the layer: also the fallback
  const r2 = await fetchClouds(FITTED, W, MH, fakeFetch([
    [(u) => u === EUMETVIEW_CAPS_URL, xmlReply("<WMS_Capabilities/>")],
    [() => true, png(fixture("clouds-clm.png"))],
  ]), () => at);
  assert.match(r2.warning ?? "", /no layer msg_fes:clm/);
  // A WMS error comes back as 200 + XML.
  const err = () => new Response("<ServiceExceptionReport/>", { headers: { "content-type": "application/vnd.ogc.se_xml" } });
  await assert.rejects(
    fetchClouds(FITTED, W, MH, fakeFetch([
      [(u) => u === EUMETVIEW_CAPS_URL, xmlReply(fixture("eumetview-clm-capabilities.xml"))],
      [() => true, err],
    ])),
    /expected an image/,
  );
});

test("fetchClouds with a slot skips the capabilities and asks GetMap at that slot", async () => {
  const seen: string[] = [];
  const r = await fetchClouds(
    FITTED,
    W,
    MH,
    fakeFetch([[(u) => u.startsWith("https://view.eumetsat.int/geoserver/wms?"), png(fixture("clouds-clm.png"))]], seen),
    () => new Date(0),
    "2026-12-04T08:45:00.000Z",
  );
  assert.equal(seen.length, 1);
  assert.equal(new URL(seen[0]).searchParams.get("time"), "2026-12-04T08:45:00.000Z");
  assert.equal(r.time.toISOString(), "2026-12-04T08:45:00.000Z");
  assert.equal(r.warning, undefined);
});

test("a non-ok answer has its body cancelled before the error", async () => {
  let cancelled = false;
  const body = new ReadableStream({ cancel: () => { cancelled = true; } });
  const fetch = fakeFetch([[() => true, () => new Response(body, { status: 500 })]]);
  await assert.rejects(fetchGrid(BBOX, fetch), /HTTP 500/);
  assert.equal(cancelled, true);
});

test("fetchGrid: 42 points in request order and the model time", async () => {
  const seen: string[] = [];
  const r = await fetchGrid(BBOX, fakeFetch([[(u) => u === gridUrl(BBOX), json(fixture("open-meteo-grid.json"))]], seen));
  assert.equal(new URL(gridUrl(BBOX, "UTC")).searchParams.get("timezone"), "UTC");
  const q = new URL(seen[0]).searchParams;
  assert.equal(q.get("longitude")!.split(",").slice(0, 6).join(","), "21.1,21.6,22.1,22.6,23.1,23.6");
  assert.equal(q.get("latitude")!.split(",").filter((_, i) => i % 6 === 0).join(","), "49,49.3,49.6,49.9,50.2,50.5,50.8");
  assert.equal(r.data.cells.length, 42);
  assert.deepEqual([r.data.cols, r.data.rows], [6, 7]);
  assert.deepEqual([r.data.cells[7].lon, r.data.cells[7].lat], [21.6, 49.3]);
  assert.equal(r.data.cells[0].temperature, -0.4);
  assert.equal(r.time.toISOString(), "2026-12-04T09:30:00.000Z"); // 10:30 local, UTC+1
  assert.throws(() => parseGrid([], BBOX), /42 locations/);
});

test("the grid asks for wind in m/s and parseGrid reads it (and rejects a missing one)", () => {
  const q = new URL(gridUrl(BBOX)).searchParams;
  assert.deepEqual(q.get("current")!.split(","), [
    "temperature_2m", "precipitation", "rain", "snowfall", "cloud_cover", "wind_speed_10m", "wind_direction_10m",
  ]);
  assert.equal(q.get("wind_speed_unit"), "ms");
  const body = JSON.parse(fixture("open-meteo-grid.json").toString("utf8")) as { current: Record<string, unknown> }[];
  const g = parseGrid(body, BBOX).data;
  assert.deepEqual([g.cells[0].windSpeed, g.cells[0].windDir], [3.5, 245]); // synthetic wind, see fixtures/README.md
  for (const c of g.cells) assert.ok(c.windSpeed > 0 && c.windDir >= 0 && c.windDir < 360);
  delete body[5].current.wind_direction_10m;
  assert.throws(() => parseGrid(body, BBOX), /wind_direction_10m is not a number/);
  body[5].current.wind_direction_10m = 270;
  body[6].current.wind_speed_10m = null;
  assert.throws(() => parseGrid(body, BBOX), /wind_speed_10m is not a number/);
});

test("LayerCache keeps the last good data on failure", async () => {
  const c = new LayerCache<number>();
  const t = new Date("2026-12-04T09:00:00Z");
  assert.equal(await c.refresh(async () => ({ data: 1, time: t })), true);
  assert.equal(await c.refresh(async () => { throw new Error("boom"); }, () => new Date(5)), false);
  assert.equal(await c.refresh(async () => { throw new Error("boom 2"); }, () => new Date(9)), false);
  assert.deepEqual([c.data, c.time, c.error, c.errorSince?.getTime()], [1, t, "boom 2", 5]);
  assert.equal(await c.refresh(async () => ({ data: 2, time: t })), true);
  assert.deepEqual([c.data, c.error, c.errorSince], [2, null, null]);
  assert.ok(c.goodAt instanceof Date);
});
