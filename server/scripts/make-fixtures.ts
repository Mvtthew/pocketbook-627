// Writes the synthetic stand-ins for the third-party captures in fixtures/:
// the RainViewer index, colour table and z7 radar tiles, and the EUMETView
// cloud mask, its legend and its GetCapabilities. Everything is drawn from
// simple shapes and the palette in src/mapcompose.ts, with the same file
// names, formats, sizes and structure as the captures, so the parsing code
// and the tests go through the same paths. Deterministic: run it again and
// the pixels come out the same.
//   npm run make-fixtures            (writes ../fixtures/)
//   npm run make-fixtures -- <dir>   (writes somewhere else)
// The Open-Meteo JSON fixtures (CC BY 4.0) are captures; the only change is
// that synthetic wind (`wind_speed_10m`, `wind_direction_10m`, see
// gridWithWind) is added to open-meteo-grid.json, which was captured before
// the server asked for wind. Its other values are left as captured.

import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import sharp from "sharp";
import { RADAR_RAIN, RADAR_SNOW_SEEN } from "../src/mapcompose.js";

const RADAR_TILE = 512;
const CLOUDS_W = 734;
const CLOUDS_H = 760;

/** The newest radar frame of the synthetic index: 2026-12-04T09:20:00Z. */
export const RADAR_FRAME_TIME = Date.UTC(2026, 11, 4, 9, 20) / 1000;
/** The latest cloud slot of the synthetic capabilities. */
export const CLOUD_SLOT = "2026-12-04T09:15:00.000Z";

type Rgba = [number, number, number, number];

function hex(c: string): Rgba {
  const v = parseInt(c, 16);
  return [(v >>> 24) & 255, (v >>> 16) & 255, (v >>> 8) & 255, v & 255];
}

/** Wobbly radius factor at angle `t`, so the shapes are not plain circles. */
const wobble = (t: number, phase: number) => 1 + 0.15 * Math.sin(3 * t + phase) + 0.07 * Math.sin(5 * t + 2 * phase);

/**
 * Normalised distance of (x, y) from a blob centre: 0 at the centre, 1 at
 * the (wobbly) radius `r`.
 */
function blobDist(x: number, y: number, cx: number, cy: number, r: number, phase: number): number {
  const dx = x + 0.5 - cx;
  const dy = y + 0.5 - cy;
  return Math.hypot(dx, dy) / (r * wobble(Math.atan2(dy, dx), phase));
}

// ---------------------------------------------------------------- radar

interface Cell {
  kind: "rain" | "snow";
  cx: number;
  cy: number;
  /** Radius where the colours stop (the faint, semi-transparent rim ends there). */
  r: number;
  phase: number;
  /** dBZ at the centre and at the rim. */
  top: number;
  rim: number;
}

/**
 * The snow pinks seen on real tiles (faintest first) in made-up dBZ bands:
 * below 10 the faint one (alpha 165, none), then 10, 15 and 20 dBZ up.
 */
function snowHex(dbz: number): string {
  const d = Math.round(dbz);
  return RADAR_SNOW_SEEN[d < 10 ? 0 : d < 15 ? 1 : d < 20 ? 2 : 3];
}

/** A palette colour for `dbz` (clamped to the table). */
function radarColour(kind: Cell["kind"], dbz: number): Rgba {
  if (kind === "snow") return hex(snowHex(dbz));
  const i = Math.max(0, Math.min(RADAR_RAIN.colors.length - 1, Math.round(dbz) - RADAR_RAIN.from));
  return hex(RADAR_RAIN.colors[i]!);
}

/**
 * One 512 × 512 RGBA tile: transparent, with each cell drawn as rings of
 * falling dBZ from `top` at the centre to `rim` at the edge. A rain cell
 * starting above 35 dBZ has a heavy core, then rain, then a semi-transparent
 * rim below 15 dBZ (which counts as none); a snow cell has snow pinks and a
 * fainter pink rim below 10 dBZ (which counts as none).
 */
async function radarTile(cells: Cell[]): Promise<Buffer> {
  const px = Buffer.alloc(RADAR_TILE * RADAR_TILE * 4);
  for (const c of cells) {
    for (let y = 0; y < RADAR_TILE; y++) {
      for (let x = 0; x < RADAR_TILE; x++) {
        const d = blobDist(x, y, c.cx, c.cy, c.r, c.phase);
        if (d > 1) continue;
        px.set(radarColour(c.kind, c.top + (c.rim - c.top) * d), (y * RADAR_TILE + x) * 4);
      }
    }
  }
  return sharp(px, { raw: { width: RADAR_TILE, height: RADAR_TILE, channels: 4 } }).png().toBuffer();
}

/**
 * The four z7 tiles over the default bbox. With the default map size the map
 * area is about x 239..730, y 494..1003 of the 1024 × 1024 mosaic, so the
 * northern tiles show only their bottom 18 px: 71/42 reaches into it with a
 * rain cell; 72/42 has its cells outside the map. 71/43 holds a big rain cell
 * with a heavy core, 72/43 a snow cell and a small rain cell.
 */
export const RADAR_TILES: Record<string, Cell[]> = {
  "71-42": [{ kind: "rain", cx: 400, cy: 430, r: 150, phase: 0.4, top: 40, rim: 8 }],
  "72-42": [
    { kind: "rain", cx: 300, cy: 200, r: 120, phase: 1.1, top: 30, rim: 8 },
    { kind: "snow", cx: 420, cy: 380, r: 60, phase: 2.0, top: 20, rim: -5 },
  ],
  "71-43": [{ kind: "rain", cx: 380, cy: 200, r: 140, phase: 1.7, top: 50, rim: 8 }],
  "72-43": [
    { kind: "snow", cx: 100, cy: 330, r: 110, phase: 0.9, top: 30, rim: -5 },
    { kind: "rain", cx: 120, cy: 80, r: 60, phase: 2.6, top: 28, rim: 8 },
  ],
};

// ---------------------------------------------------------------- clouds

const LAND: Rgba = [0x00, 0xc0, 0x00, 255];
const WATER: Rgba = [0x00, 0x00, 0xff, 255];
const CLOUD: Rgba = [0xff, 0xff, 0xff, 255];

/** Cloud blobs over the 734 × 760 map area: centre, radius, phase. */
export const CLOUD_BLOBS: [cx: number, cy: number, r: number, phase: number][] = [
  [470, 590, 200, 0.7], // over Krosno and Sanok
  [600, 690, 120, 2.1], // Bieszczady
  [180, 160, 130, 1.3], // north-west
  [560, 120, 70, 0.2],
];
/** A lake: an ellipse of water (clear sky over water is blue). */
const LAKE = { cx: 250, cy: 470, rx: 60, ry: 35 };
/** Width of the blend at cloud edges, in units of the normalised distance. */
const EDGE = 0.04;

/**
 * The cloud mask as EUMETView draws it (an opaque RGB picture): green land,
 * a blue lake, white cloud blobs whose edges blend into the background over a
 * few pixels (so some edge pixels fall on either side of the cloud test).
 */
async function cloudsPng(): Promise<Buffer> {
  const px = Buffer.alloc(CLOUDS_W * CLOUDS_H * 3);
  for (let y = 0; y < CLOUDS_H; y++) {
    for (let x = 0; x < CLOUDS_W; x++) {
      const lx = (x + 0.5 - LAKE.cx) / LAKE.rx;
      const ly = (y + 0.5 - LAKE.cy) / LAKE.ry;
      const ground = lx * lx + ly * ly <= 1 ? WATER : LAND;
      let cover = 0;
      for (const [cx, cy, r, phase] of CLOUD_BLOBS) {
        const d = blobDist(x, y, cx, cy, r, phase);
        cover = Math.max(cover, Math.min(1, Math.max(0, (1 + EDGE - d) / (2 * EDGE))));
      }
      for (let k = 0; k < 3; k++) px[(y * CLOUDS_W + x) * 3 + k] = Math.round(ground[k]! + (CLOUD[k]! - ground[k]!) * cover);
    }
  }
  return sharp(px, { raw: { width: CLOUDS_W, height: CLOUDS_H, channels: 3 } }).png().toBuffer();
}

/**
 * A legend like the WMS GetLegendGraphic answer: 640 × 80, palette PNG with
 * transparency, three swatches (cloud, clear land, clear water) with a dark
 * frame on a transparent background. No text.
 */
async function legendPng(): Promise<Buffer> {
  const w = 640;
  const h = 80;
  const px = Buffer.alloc(w * h * 4);
  const swatches: Rgba[] = [CLOUD, LAND, WATER];
  swatches.forEach((c, i) => {
    const x0 = 20 + i * 210;
    for (let y = 20; y < 60; y++) {
      for (let x = x0; x < x0 + 180; x++) {
        const frame = y === 20 || y === 59 || x === x0 || x === x0 + 179;
        px.set(frame ? [0x33, 0x33, 0x33, 255] : c, (y * w + x) * 4);
      }
    }
  });
  return sharp(px, { raw: { width: w, height: h, channels: 4 } }).png({ palette: true, colours: 8, dither: 0 }).toBuffer();
}

function capabilitiesXml(): string {
  return `<?xml version="1.0" encoding="UTF-8"?><!-- Synthetic fixture (scripts/make-fixtures.ts): the shape of the EUMETView per-layer WMS 1.3.0 GetCapabilities, only what latestCloudTime reads, with made-up times. -->
<WMS_Capabilities version="1.3.0" xmlns="http://www.opengis.net/wms">
  <Capability>
    <Layer>
      <Title>Synthetic WMS</Title>
      <Layer queryable="1" opaque="0">
        <Name>clm</Name>
        <Title>Cloud mask (synthetic)</Title>
        <CRS>EPSG:3857</CRS>
        <Dimension name="time" default="2026-12-04T09:15:00Z" units="ISO8601" nearestValue="1">2024-01-01T00:00:00.000Z/${CLOUD_SLOT}/PT15M</Dimension>
      </Layer>
      <Layer queryable="1" opaque="0">
        <Name>other</Name>
        <Dimension name="time" units="ISO8601">2030-01-01T00:00:00.000Z</Dimension>
      </Layer>
    </Layer>
  </Capability>
</WMS_Capabilities>
`;
}

function indexJson(): string {
  const past = [3, 2, 1, 0].map((k) => ({
    time: RADAR_FRAME_TIME - 600 * k,
    path: `/v2/radar/synthetic${String(4 - k).padStart(3, "0")}`,
  }));
  return JSON.stringify({
    version: "2.0",
    generated: RADAR_FRAME_TIME + 30,
    host: "https://tilecache.rainviewer.com",
    radar: { past, nowcast: [] },
    satellite: { infrared: [] },
  });
}

/**
 * The colour table in the layout of RainViewer's CSV (a header, then a block
 * of 128 rows from -32 to 95 dBZ for rain and an unlabelled second block for
 * snow), with only the scheme the code uses: the rain block from the palette
 * in src/mapcompose.ts (transparent below the table, the last entry above it),
 * the snow block from the snow pinks seen on real tiles in the bands of
 * `snowHex` (transparent below -5 dBZ).
 */
function colorsCsv(): string {
  const rows = ["dBZ / RGBA,Universal Blue"];
  for (let dbz = -32; dbz <= 95; dbz++) {
    const i = dbz - RADAR_RAIN.from;
    const c = i < 0 ? "00000000" : RADAR_RAIN.colors[Math.min(i, RADAR_RAIN.colors.length - 1)]!;
    rows.push(`${dbz},#${c}`);
  }
  for (let dbz = -32; dbz <= 95; dbz++) rows.push(`${dbz},#${dbz < -5 ? "00000000" : snowHex(dbz)}`);
  return rows.join("\n") + "\n";
}

// ---------------------------------------------------------------- grid wind

/**
 * Synthetic wind for location `k` of the 6 × 7 grid (row-major, south to
 * north, west to east): a westerly that veers and strengthens to the north
 * and east, about 13-40 km/h, with a calmer corner in the south-west.
 * `[speed m/s (1 decimal), direction degrees from (integer)]`.
 */
export function syntheticWind(k: number): [speed: number, dir: number] {
  const i = k % 6;
  const j = Math.floor(k / 6);
  const speed = 3.5 + 0.9 * j + 0.6 * i + 0.8 * Math.sin(0.9 * i + 0.6 * j);
  const dir = 245 + 9 * j - 5 * i + 10 * Math.sin(0.7 * i - 0.5 * j);
  return [Math.round(speed * 10) / 10, (Math.round(dir) + 360) % 360];
}

/**
 * The captured grid JSON text with synthetic wind added to each location
 * (after `cloud_cover` in `current` and `current_units`), formatting kept.
 * Idempotent: text that already has wind is returned unchanged.
 */
export function gridWithWind(text: string): string {
  if (text.includes("wind_speed_10m")) return text;
  let k = 0;
  return text
    .replace(/^(\s*)"cloud_cover": "%"/gm, (_m, ind: string) =>
      `${ind}"cloud_cover": "%",\n${ind}"wind_speed_10m": "m/s",\n${ind}"wind_direction_10m": "\u00b0"`)
    .replace(/^(\s*)"cloud_cover": (-?[\d.]+)/gm, (_m, ind: string, v: string) => {
      const [sp, dir] = syntheticWind(k++);
      return `${ind}"cloud_cover": ${v},\n${ind}"wind_speed_10m": ${sp.toFixed(1)},\n${ind}"wind_direction_10m": ${dir}`;
    });
}

async function main(argv: string[]): Promise<void> {
  const here = fileURLToPath(new URL(".", import.meta.url));
  const dir = resolve(argv[0] ?? join(here, "../fixtures"));
  mkdirSync(dir, { recursive: true });
  const out = (name: string, data: string | Buffer) => {
    writeFileSync(join(dir, name), data);
    console.log(`${join(dir, name)}: ${data.length} bytes`);
  };
  for (const [xy, cells] of Object.entries(RADAR_TILES)) out(`radar-7-${xy}.png`, await radarTile(cells));
  out("rainviewer-index.json", indexJson());
  out("rainviewer-colors.csv", colorsCsv());
  out("clouds-clm.png", await cloudsPng());
  out("clouds-clm-legend.png", await legendPng());
  out("eumetview-clm-capabilities.xml", capabilitiesXml());
  out("open-meteo-grid.json", gridWithWind(readFileSync(join(here, "../fixtures/open-meteo-grid.json"), "utf8")));
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main(process.argv.slice(2)).catch((err: unknown) => {
    console.error(err instanceof Error ? err.message : err);
    process.exit(1);
  });
}
