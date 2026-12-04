import assert from "node:assert/strict";
import { test } from "node:test";
import { fitBbox } from "../src/mapgeo.js";
import { gridPoints } from "../src/mapsources.js";
import {
  comets,
  compass,
  gridInterpolator,
  type Streamline,
  streamlines,
  WIND,
  WIND_CLASSES,
  WIND_UNIT,
  windClass,
  type WindField,
  windField,
  type WindGrid,
  windLegendLabels,
  windLegendSvg,
  windSummary,
  windSvg,
  windUV,
} from "../src/wind.js";

const BBOX = [21.1, 49.0, 23.6, 50.85] as const;
const W = 734;
const MH = 760;
const FITTED = fitBbox(BBOX, W, MH);
const D_TEST = WIND.dSep * WIND.dTestRatio;

function grid(f: (i: number, j: number) => [speed: number, dir: number]): WindGrid {
  const cells = gridPoints(BBOX).map((p, k) => {
    const [windSpeed, windDir] = f(k % 6, Math.floor(k / 6));
    return { ...p, windSpeed, windDir };
  });
  return { cols: 6, rows: 7, cells };
}

const uniform = (speed: number, dir: number) => grid(() => [speed, dir]);
/** A fixture-like grid: SW to W, faster to the east and north. */
const mixed = grid((i, j) => [1 + i * 2.5 + j * 0.8, 230 + j * 12 - i * 6]);

function points(l: Streamline): [number, number][] {
  const out: [number, number][] = [];
  for (let i = 0; i < l.pts.length; i += 2) out.push([l.pts[i], l.pts[i + 1]]);
  return out;
}

function arcLength(l: Streamline): number {
  const p = points(l);
  let s = 0;
  for (let i = 1; i < p.length; i++) s += Math.hypot(p[i][0] - p[i - 1][0], p[i][1] - p[i - 1][1]);
  return s;
}

/** Smallest distance between samples of different lines (brute force over a coarse hash). */
function minCrossLineDistance(lines: Streamline[]): number {
  const cell = WIND.dSep;
  const hash = new Map<string, [number, number, number][]>();
  lines.forEach((l, id) => {
    for (const [x, y] of points(l)) {
      const key = `${Math.floor(x / cell)},${Math.floor(y / cell)}`;
      if (!hash.has(key)) hash.set(key, []);
      hash.get(key)!.push([x, y, id]);
    }
  });
  let best = Infinity;
  lines.forEach((l, id) => {
    for (const [x, y] of points(l)) {
      const ci = Math.floor(x / cell);
      const cj = Math.floor(y / cell);
      for (let dj = -1; dj <= 1; dj++) {
        for (let di = -1; di <= 1; di++) {
          for (const [px, py, pid] of hash.get(`${ci + di},${cj + dj}`) ?? []) {
            if (pid !== id) best = Math.min(best, Math.hypot(px - x, py - y));
          }
        }
      }
    }
  });
  return best;
}

test("u/v and screen direction: from N blows down the screen, from W to the right", () => {
  const [u, v] = windUV(10, 0);
  assert.ok(Math.abs(u) < 1e-9 && Math.abs(v + 10) < 1e-9);
  const n = windField(uniform(10, 0), FITTED, W, MH).at(W / 2, MH / 2)!;
  assert.ok(n[1] > 9.99 && Math.abs(n[0]) < 1e-6, `${n}`);
  const w = windField(uniform(10, 270), FITTED, W, MH).at(W / 2, MH / 2)!;
  assert.ok(w[0] > 9.99 && Math.abs(w[1]) < 1e-6, `${w}`);
  assert.equal(windField(uniform(10, 270), FITTED, W, MH).at(W, 0), null);
  assert.equal(windField(uniform(10, 270), FITTED, W, MH).at(-0.1, 10), null);
});

test("interpolation returns the node values at the nodes", () => {
  const interp = gridInterpolator(mixed);
  for (const c of mixed.cells) {
    const [u, v] = interp(c.lon, c.lat);
    const [eu, ev] = windUV(c.windSpeed, c.windDir);
    assert.ok(Math.abs(u - eu) < 1e-9 && Math.abs(v - ev) < 1e-9);
  }
});

test("a constant field stays constant everywhere, including the extrapolated border", () => {
  const f = windField(uniform(7, 200), FITTED, W, MH);
  const [eu, ev] = windUV(7, 200);
  for (let y = 0; y < MH; y += 13.7) {
    for (let x = 0; x < W; x += 11.3) {
      const [vx, vy] = f.at(x, y)!;
      assert.ok(Math.abs(vx - eu) < 1e-9 && Math.abs(vy + ev) < 1e-9);
    }
  }
  const corner = f.at(W - 0.01, MH - 0.01)!;
  assert.ok(Math.abs(corner[0] - eu) < 1e-9);
});

test("uniform field: straight, parallel, evenly spaced lines", () => {
  const lines = streamlines(windField(uniform(8, 270), FITTED, W, MH), W, MH);
  assert.ok(lines.length >= 15, `${lines.length} lines`);
  const ys: number[] = [];
  for (const l of lines) {
    const p = points(l);
    const y0 = p[0][1];
    for (const [, y] of p) assert.ok(Math.abs(y - y0) < 1e-3, "straight and horizontal");
    for (let i = 1; i < p.length; i++) assert.ok(p[i][0] > p[i - 1][0], "downstream order");
    ys.push(y0);
  }
  ys.sort((a, b) => a - b);
  for (let i = 1; i < ys.length; i++) {
    const d = ys[i] - ys[i - 1];
    assert.ok(d >= D_TEST - 1e-6 && d <= 1.6 * WIND.dSep, `gap ${d}`);
  }
  assert.ok(minCrossLineDistance(lines) >= D_TEST - WIND.step);
});

test("vortex: lines terminate, stay apart and do not cross", () => {
  const cx = W / 2;
  const cy = MH / 2;
  const vortex: WindField = {
    at(x, y) {
      if (!(x >= 0 && y >= 0 && x < W && y < MH)) return null;
      return [-(y - cy) * 0.05, (x - cx) * 0.05];
    },
  };
  const lines = streamlines(vortex, W, MH);
  assert.ok(lines.length > 5);
  for (const l of lines) {
    assert.ok(arcLength(l) <= WIND.maxLen + WIND.step);
    assert.ok(arcLength(l) >= WIND.minLen);
    // Loops are cut: own samples far apart along the line stay at least d_test apart.
    const p = points(l);
    const skip = Math.round((2 * WIND.dSep) / WIND.step);
    for (let i = 0; i < p.length; i += 3) {
      for (let j = i + skip + 1; j < p.length; j += 3) {
        assert.ok(Math.hypot(p[i][0] - p[j][0], p[i][1] - p[j][1]) >= D_TEST - 2 * WIND.step);
      }
    }
  }
  assert.ok(minCrossLineDistance(lines) >= D_TEST - WIND.step);
});

test("a calm grid gives no lines", () => {
  const lines = streamlines(windField(uniform(WIND.vMin * 0.9, 90), FITTED, W, MH), W, MH);
  assert.equal(lines.length, 0);
  assert.equal(windSvg(lines), '<g class="wind"></g>');
});

test("deterministic: two runs give the same lines and SVG", () => {
  const a = streamlines(windField(mixed, FITTED, W, MH), W, MH);
  const b = streamlines(windField(mixed, FITTED, W, MH), W, MH);
  assert.deepEqual(a, b);
  assert.equal(windSvg(a), windSvg(b));
  assert.ok(windSvg(a).includes("<path"));
});

test("comet heads lie downstream and the taper grows from tail to head", () => {
  const lines = streamlines(windField(uniform(8, 270), FITTED, W, MH), W, MH);
  const cs = comets(lines);
  assert.ok(cs.length > lines.length, "long lines are cut into several comets");
  for (const c of cs) {
    assert.ok(c.tip[0] > c.pts[0], "head east of tail for a west wind");
    for (let i = 1; i < c.hw.length; i++) assert.ok(c.hw[i] >= c.hw[i - 1] - 1e-12);
    assert.ok(c.headHalf > c.hw[c.hw.length - 1]);
  }
  const mixedComets = comets(streamlines(windField(mixed, FITTED, W, MH), W, MH));
  for (const c of mixedComets) for (let i = 1; i < c.hw.length; i++) assert.ok(c.hw[i] >= c.hw[i - 1] - 1e-12);
  // Comets are about cometLen long (the first and last of a line may be up to 40% longer or shorter).
  for (const c of cs) {
    const len = Math.hypot(c.tip[0] - c.pts[0], c.tip[1] - c.pts[1]);
    assert.ok(len <= 1.5 * WIND.cometLen + WIND.step, `${len}`);
  }
});

test("classes and legend follow WIND_UNIT", () => {
  assert.deepEqual(windLegendLabels(), ["<10", "10-25", "25-45", ">45 km/h"]);
  const svg = windLegendSvg(12, 800, "DejaVu Sans");
  assert.ok(svg.includes(`&gt;45 ${WIND_UNIT.label}`) && svg.includes("&lt;10"));
  assert.ok(svg.includes('font-family="DejaVu Sans"'));
  assert.equal(windClass(2.0), WIND_CLASSES[0]); // 7.2 km/h
  assert.equal(windClass(3.0), WIND_CLASSES[1]); // 10.8 km/h
  assert.equal(windClass(13), WIND_CLASSES[3]); // 46.8 km/h
  // A local copy in m/s: perMs 1 changes the class choice and the labels.
  const ms = [
    { min: 0, width: 1.4, level: 6 },
    { min: 3, width: 2.2, level: 0 },
    { min: 7, width: 3.4, level: 0 },
    { min: 12, width: 5, level: 0 },
  ];
  assert.deepEqual(windLegendLabels(ms, { label: "m/s" }), ["<3", "3-7", "7-12", ">12 m/s"]);
  assert.equal(windClass(3.0, ms, { perMs: 1 }), ms[1]);
  assert.equal(windClass(13, ms, { perMs: 1 }), ms[3]);
  assert.equal(windClass(5, ms, { perMs: 3.6 }), ms[3]);
});

test("windSummary: strongest cell in km/h with an 8-point direction", () => {
  const g = grid((i, j) => (i === 3 && j === 4 ? [11.1, 268] : [2, 90]));
  assert.equal(windSummary(g), "max 40 km/h from W");
  assert.equal(windSummary({ cols: 0, rows: 0, cells: [] }), "");
  assert.equal(compass(0), "N");
  assert.equal(compass(359), "N");
  assert.equal(compass(135), "SE");
  assert.equal(compass(-90), "W");
});

test("performance: streamlines on the fixture-like grid under 200 ms", () => {
  const field = windField(mixed, FITTED, W, MH);
  streamlines(field, W, MH); // warm-up
  const t0 = performance.now();
  const lines = streamlines(windField(mixed, FITTED, W, MH), W, MH);
  const ms = performance.now() - t0;
  assert.ok(lines.length > 10);
  assert.ok(ms < 200, `${ms.toFixed(1)} ms`);
});
