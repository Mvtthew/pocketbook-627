import assert from "node:assert/strict";
import { test } from "node:test";
import { fitBbox, LEGEND_HEIGHT, lonLatToMerc, mapArea, mercToLonLat, tilePx, tileRange, toPx } from "../src/mapgeo.js";

const BBOX = [21.1, 49.0, 23.6, 50.8] as const;
const W = 734;
const MH = 952 - LEGEND_HEIGHT;

test("mapArea leaves the legend strip", () => {
  assert.deepEqual(mapArea(734, 952), { width: 734, height: 848 });
});

test("lonLatToMerc and back", () => {
  const [x, y] = lonLatToMerc(22, 50);
  assert.ok(Math.abs(x - 2449028.9) < 1);
  assert.ok(Math.abs(y - 6446275.8) < 1);
  const [lon, lat] = mercToLonLat(x, y);
  assert.ok(Math.abs(lon - 22) < 1e-9 && Math.abs(lat - 50) < 1e-9);
});

test("fitBbox keeps the aspect and contains the input bbox", () => {
  for (const [w, h] of [[W, MH], [300, 900], [1000, 200]]) {
    const f = fitBbox(BBOX, w, h);
    assert.ok(Math.abs((f.maxX - f.minX) / (f.maxY - f.minY) - w / h) < 1e-9);
    const [x0, y0] = lonLatToMerc(BBOX[0], BBOX[1]);
    const [x1, y1] = lonLatToMerc(BBOX[2], BBOX[3]);
    assert.ok(f.minX <= x0 + 1e-6 && f.minY <= y0 + 1e-6 && f.maxX >= x1 - 1e-6 && f.maxY >= y1 - 1e-6);
    // Widened in one direction only.
    assert.ok(Math.abs(f.minX - x0) < 1e-6 || Math.abs(f.minY - y0) < 1e-6);
  }
});

test("default bbox at z7 is tiles x 71-72, y 42-43", () => {
  const r = tileRange(7, fitBbox(BBOX, W, MH));
  assert.deepEqual(r, { z: 7, xMin: 71, xMax: 72, yMin: 42, yMax: 43 });
  const p = tilePx(r, fitBbox(BBOX, W, MH), 512);
  assert.ok(p.left >= 0 && p.top >= 0 && p.left + p.width <= 1024 && p.top + p.height <= 1024);
  // The cut is (roughly) square-pixelled like the map area.
  assert.ok(Math.abs(p.width / p.height - W / MH) < 1e-9);
});

test("the fitted corners map to the image corners", () => {
  const f = fitBbox(BBOX, W, MH);
  const [lon0, lat1] = mercToLonLat(f.minX, f.maxY);
  const [lon1, lat0] = mercToLonLat(f.maxX, f.minY);
  const close = (a: [number, number], b: [number, number]) => Math.abs(a[0] - b[0]) < 1e-6 && Math.abs(a[1] - b[1]) < 1e-6;
  assert.ok(close(toPx(lon0, lat1, f, W, MH), [0, 0]));
  assert.ok(close(toPx(lon1, lat0, f, W, MH), [W, MH]));
  assert.ok(close(toPx(lon0, lat0, f, W, MH), [0, MH]));
  // The input bbox's centre is the image centre.
  const [cx, cy] = mercToLonLat((f.minX + f.maxX) / 2, (f.minY + f.maxY) / 2);
  assert.ok(close(toPx(cx, cy, f, W, MH), [W / 2, MH / 2]));
});
