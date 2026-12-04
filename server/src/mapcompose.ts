// Map compositor: classifies the radar and cloud layers, applies the grid snow
// fallback, paints the 16-gray picture and overlays outline, cities, title and
// legend as one SVG (sharp). Pure apart from sharp and reading the outline asset.

import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import sharp from "sharp";
import { CITIES, type City } from "./cities.js";
import { LEGEND_HEIGHT, type MercBox, pxToLonLat, toPx } from "./mapgeo.js";
import type { GridData } from "./mapsources.js";
import type { MapImage } from "./server.js";

// ---------------------------------------------------------------- radar palette

// RainViewer scheme 2 "Universal Blue", RRGGBBAA; dBZ = from + index.
// Below `from`: alpha 0. Above the last entry: same as the last entry.
export const RADAR_RAIN = {
  from: -10,
  colors: [
    // -10..14: semi-transparent ("below 15 dBZ" => none)
    "63615914", "66635a19", "69665c1e", "6c685d24", "6f6b5f29", "726e612e", "75706234", "78736439", "7c75653e", "7f786744",
    "827b6949", "857d6a4e", "88806c54", "8b826d59", "8e856f5e", "92887164", "9e93756e", "aa9e7978", "b6a97e82", "c2b4828c",
    "cec08796", "d2c48ba0", "d6c88faa", "dacc93b4", "ded097be",
    // 15..34: rain
    "88ddeeff", "6cd1ebff", "51c5e8ff", "36bae5ff", "1baee2ff", "00a3e0ff", "009ad5ff", "0091caff", "0088bfff", "007fb4ff",
    "0077aaff", "0070a3ff", "00699cff", "006295ff", "005b8eff", "005588ff", "005180ff", "004e78ff", "004a70ff", "004768ff",
    // 35..: heavy
    "ffee00ff", "ffe000ff", "ffd200ff", "ffc500ff", "ffb700ff", "ffaa00ff", "ff9f00ff", "ff9500ff", "ff8b00ff", "ff8100ff",
    "ff4400ff", "f23600ff", "e62800ff", "d91b00ff", "cd0d00ff", "c10000ff", "a80000ff", "8f0000ff", "760000ff", "5d0000ff",
    "ffaaffff", "ff9fffff", "ff95ffff", "ff8bffff", "ff81ffff", "ff77ffff", "ff6cffff", "ff62ffff", "ff58ffff", "ff4effff",
    // 65..74 white, 75.. green
    "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff", "ffffffff",
    "00ff00ff",
  ],
} as const;

// Snow (tile option `_1`): real tiles draw it as a pink ramp that is not in the
// colour table. Colours seen on RainViewer tiles (scheme 2, `0_1`) at -0.3 °C on
// 2026-12-04, RRGGBBAA, faintest first. They are recognised by hue
// (`isSnowPink`), not by nearest colour; this list is for tests and fixtures.
export const RADAR_SNOW_SEEN = ["ffcfdda5", "ffc0d3d8", "ffbdd1e5", "ffa3bfff"] as const;

/**
 * Lowest alpha that counts as an echo for snow pink: above the most opaque
 * "none" entry of the rain table (14 dBZ, alpha 0xbe), so a pink as faint as
 * rain below 15 dBZ is none too.
 */
export const RADAR_ECHO_MIN_ALPHA = parseInt(RADAR_RAIN.colors[14 - RADAR_RAIN.from]!.slice(6), 16) + 1;

/**
 * Whether an RGB colour is the snow pink: red-dominant with blue above green
 * (pink to light magenta). The rain table never matches: its magentas have
 * blue = red (r − b ≥ 16 fails), its yellows/reds have no blue above green,
 * its blues/greens are not red-dominant, the semi-transparent grays have
 * blue below green and white has no hue.
 */
export function isSnowPink(r: number, g: number, b: number): boolean {
  return r >= 128 && b > g && r - b >= 16 && r - g >= 24;
}

/** Radar classes. */
export const NONE = 0;
export const RAIN = 1;
export const HEAVY = 2;
export const SNOW = 3;

/** Gray levels (value = level × 17). Rain, heavy rain and snow are black patterns over the clear/cloud gray. */
export const LEVEL = { clear: 15, cloud: 12, ink: 0 } as const;

/**
 * Precipitation patterns, in image coordinates (so they line up across
 * regions and are the same at every build):
 * - rain: "/" lines, period `rain` px along x, `lineWidth` px thick (in x);
 * - heavy rain: "/" and "\" lines (crosshatch), period `heavy` px;
 * - snow: "*" marks (arm length `starArm`, diagonals `starDiag`) on a grid of
 *   `snow` px, every other row shifted by half a cell.
 */
export const PATTERN = { rain: 8, heavy: 6, lineWidth: 2, snow: 18, starArm: 4, starDiag: 3 } as const;

const mod = (a: number, m: number) => ((a % m) + m) % m;

/** Whether (x, y) is ink in the pattern of class `cls` (NONE: never). */
export function patternInk(cls: number, x: number, y: number): boolean {
  if (cls === RAIN) return mod(x + y, PATTERN.rain) < PATTERN.lineWidth;
  if (cls === HEAVY) return mod(x + y, PATTERN.heavy) < PATTERN.lineWidth || mod(x - y, PATTERN.heavy) < PATTERN.lineWidth;
  if (cls === SNOW) {
    const s = PATTERN.snow;
    const half = Math.floor(s / 2);
    const row = Math.floor(y / s);
    const dy = y - row * s - half;
    const dx = mod(x + (row % 2 ? half : 0), s) - half;
    const ax = Math.abs(dx);
    const ay = Math.abs(dy);
    if (dx === 0) return ay <= PATTERN.starArm;
    if (dy === 0) return ax <= PATTERN.starArm;
    return ax === ay && ax <= PATTERN.starDiag;
  }
  return false;
}

interface PaletteEntry {
  r: number;
  g: number;
  b: number;
  a: number;
  cls: number;
}

function hexEntry(hex: string, cls: number): PaletteEntry {
  const v = parseInt(hex, 16);
  return { r: (v >>> 24) & 255, g: (v >>> 16) & 255, b: (v >>> 8) & 255, a: v & 255, cls };
}

/** The table used for nearest matching, with the class of each colour. */
export const RADAR_PALETTE: readonly PaletteEntry[] = [
  hexEntry("00000000", NONE),
  ...RADAR_RAIN.colors.map((c, i) => {
    const dbz = RADAR_RAIN.from + i;
    return hexEntry(c, dbz < 15 ? NONE : dbz < 35 ? RAIN : HEAVY);
  }),
];

/**
 * RGBA radar pixels → classes (0 none, 1 rain, 2 heavy rain, 3 snow). Snow
 * pink (`isSnowPink`) is snow when its alpha is at least
 * `RADAR_ECHO_MIN_ALPHA`, else none; any other colour takes the class of the
 * nearest rain palette colour. Alpha 0 is none.
 */
export function classifyRadar(rgba: Uint8Array, channels = 4): Uint8Array {
  const n = Math.floor(rgba.length / channels);
  const out = new Uint8Array(n);
  const memo = new Map<number, number>();
  for (let i = 0; i < n; i++) {
    const o = i * channels;
    const a = channels === 4 ? rgba[o + 3] : 255;
    if (a === 0) continue;
    const r = rgba[o];
    const g = rgba[o + 1];
    const b = rgba[o + 2];
    const key = ((r << 24) | (g << 16) | (b << 8) | a) >>> 0;
    let cls = memo.get(key);
    if (cls === undefined && isSnowPink(r, g, b)) {
      cls = a >= RADAR_ECHO_MIN_ALPHA ? SNOW : NONE;
      memo.set(key, cls);
    }
    if (cls === undefined) {
      let best = Infinity;
      cls = NONE;
      for (const p of RADAR_PALETTE) {
        const d = (p.r - r) ** 2 + (p.g - g) ** 2 + (p.b - b) ** 2 + (p.a - a) ** 2;
        if (d < best) {
          best = d;
          cls = p.cls;
        }
      }
      memo.set(key, cls);
    }
    out[i] = cls;
  }
  return out;
}

/**
 * EUMETView CLM pixels → cloud mask (1 = cloud). Cloud is white; clear sky is
 * green (land) or blue (water), so cloud = red > 128 and blue > 128. Edge
 * blends between the two fall on either side of that threshold.
 */
export function classifyClouds(rgba: Uint8Array, channels = 4): Uint8Array {
  const n = Math.floor(rgba.length / channels);
  const out = new Uint8Array(n);
  for (let i = 0; i < n; i++) {
    const o = i * channels;
    if (channels === 4 && rgba[o + 3] < 128) continue;
    out[i] = rgba[o] > 128 && rgba[o + 2] > 128 ? 1 : 0;
  }
  return out;
}

// ---------------------------------------------------------------- grid helpers

function columnLons(fitted: MercBox, w: number, h: number): Float64Array {
  const a = new Float64Array(w);
  for (let x = 0; x < w; x++) a[x] = pxToLonLat(x, 0, fitted, w, h)[0];
  return a;
}

function rowLats(fitted: MercBox, w: number, h: number): Float64Array {
  const a = new Float64Array(h);
  for (let y = 0; y < h; y++) a[y] = pxToLonLat(0, y, fitted, w, h)[1];
  return a;
}

function nearestCell(grid: GridData, lon: number, lat: number): number {
  const k = Math.cos((lat * Math.PI) / 180);
  let best = Infinity;
  let idx = 0;
  for (let i = 0; i < grid.cells.length; i++) {
    const c = grid.cells[i];
    const d = ((c.lon - lon) * k) ** 2 + (c.lat - lat) ** 2;
    if (d < best) {
      best = d;
      idx = i;
    }
  }
  return idx;
}

/** Whether a grid cell says that precipitation there falls as snow. */
export function cellIsSnowy(c: GridData["cells"][number]): boolean {
  return c.snowfall > 0 || (c.temperature <= 0.5 && c.precipitation > 0);
}

/**
 * Grid snow fallback, in place on the radar classes of a `w` × `h` area:
 * - radar rain (1 or 2) whose nearest grid cell has `snowfall > 0`, or
 *   `temperature ≤ 0.5` with `precipitation > 0`, becomes snow;
 * - when the radar has no snow anywhere but some cell has `snowfall > 0`,
 *   every pixel whose nearest cell has snowfall becomes snow.
 * Returns the number of snow pixels afterwards.
 */
export function snowFallback(classes: Uint8Array, grid: GridData, fitted: MercBox, w: number, h: number): number {
  const lons = columnLons(fitted, w, h);
  const lats = rowLats(fitted, w, h);
  const snowy = grid.cells.map(cellIsSnowy);
  const anySnowfall = grid.cells.some((c) => c.snowfall > 0);
  let radarSnow = false;
  for (let i = 0; i < classes.length; i++) if (classes[i] === SNOW) { radarSnow = true; break; }
  const paintAll = !radarSnow && anySnowfall;
  let count = 0;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = y * w + x;
      const cls = classes[i];
      if (cls === RAIN || cls === HEAVY || (paintAll && cls === NONE)) {
        const k = nearestCell(grid, lons[x], lats[y]);
        if (cls === NONE ? grid.cells[k].snowfall > 0 : snowy[k]) classes[i] = SNOW;
      }
      if (classes[i] === SNOW) count++;
    }
  }
  return count;
}

/**
 * Cloud mask from the grid (`MAP_CLOUDS=grid`): `cloud_cover` interpolated
 * bilinearly between the grid points, cloud where it is ≥ `threshold` %.
 */
export function gridCloudMask(grid: GridData, fitted: MercBox, w: number, h: number, threshold = 50): Uint8Array {
  const { cols, rows, cells } = grid;
  const lon0 = cells[0].lon;
  const lat0 = cells[0].lat;
  const dLon = cols > 1 ? (cells[cols - 1].lon - lon0) / (cols - 1) : 1;
  const dLat = rows > 1 ? (cells[(rows - 1) * cols].lat - lat0) / (rows - 1) : 1;
  const lons = columnLons(fitted, w, h);
  const lats = rowLats(fitted, w, h);
  const at = (i: number, j: number) => cells[j * cols + i].cloudCover;
  const out = new Uint8Array(w * h);
  for (let y = 0; y < h; y++) {
    const fj = Math.min(rows - 1, Math.max(0, (lats[y] - lat0) / dLat));
    const j0 = Math.min(rows - 2, Math.floor(fj));
    const tj = rows > 1 ? fj - j0 : 0;
    for (let x = 0; x < w; x++) {
      const fi = Math.min(cols - 1, Math.max(0, (lons[x] - lon0) / dLon));
      const i0 = Math.min(cols - 2, Math.floor(fi));
      const ti = cols > 1 ? fi - i0 : 0;
      const v =
        cols > 1 && rows > 1
          ? (at(i0, j0) * (1 - ti) + at(i0 + 1, j0) * ti) * (1 - tj) + (at(i0, j0 + 1) * (1 - ti) + at(i0 + 1, j0 + 1) * ti) * tj
          : cells[0].cloudCover;
      out[y * w + x] = v >= threshold ? 1 : 0;
    }
  }
  return out;
}

// ---------------------------------------------------------------- fixture layers

/** Fixed layer times used in fixture mode. */
export const SYNTHETIC_TIMES = {
  radar: new Date(1796376000 * 1000), // the newest frame of fixtures/rainviewer-index.json
  clouds: new Date(Date.UTC(2026, 11, 4, 9, 15)),
} as const;

function blob(
  out: Uint8Array,
  w: number,
  h: number,
  cx: number,
  cy: number,
  r0: number,
  phase: number,
  value: number,
  onlyOver?: number,
): void {
  const reach = Math.ceil(r0 * 1.4);
  for (let y = Math.max(0, Math.floor(cy - reach)); y < Math.min(h, cy + reach); y++) {
    for (let x = Math.max(0, Math.floor(cx - reach)); x < Math.min(w, cx + reach); x++) {
      const dx = x + 0.5 - cx;
      const dy = y + 0.5 - cy;
      const t = Math.atan2(dy, dx);
      const r = r0 * (1 + 0.18 * Math.sin(3 * t + phase) + 0.09 * Math.sin(5 * t + 2 * phase));
      if (dx * dx + dy * dy <= r * r && (onlyOver === undefined || out[y * w + x] === onlyOver)) out[y * w + x] = value;
    }
  }
}

/**
 * Deterministic layers for fixture mode (no network), for a `w` × `h` map
 * area: a cloud blob over Krosno and Sanok, a rain blob with a heavy core
 * around Krosno and a snow blob south-east of it (Bieszczady). Sizes scale
 * with the area width.
 */
export function syntheticLayers(
  fitted: MercBox,
  w: number,
  h: number,
): { radar: Uint8Array; clouds: Uint8Array; times: { radar: Date; clouds: Date } } {
  const s = w / 734;
  const px = (lon: number, lat: number) => toPx(lon, lat, fitted, w, h);
  const clouds = new Uint8Array(w * h);
  const radar = new Uint8Array(w * h);
  const [kx, ky] = px(21.77, 49.69); // Krosno
  const [ex, ey] = px(22.35, 49.3); // Bieszczady
  blob(clouds, w, h, kx + 50 * s, ky + 10 * s, 190 * s, 0.7, 1);
  blob(clouds, w, h, ex, ey, 110 * s, 2.1, 1);
  blob(radar, w, h, kx - 10 * s, ky + 5 * s, 85 * s, 1.3, RAIN);
  blob(radar, w, h, kx - 25 * s, ky + 15 * s, 32 * s, 0.2, HEAVY, RAIN);
  blob(radar, w, h, ex, ey, 70 * s, 2.6, SNOW);
  return { radar, clouds, times: { ...SYNTHETIC_TIMES } };
}

// ---------------------------------------------------------------- compose

export interface ComposeInput {
  /** Whole image size (map area + legend strip). */
  width: number;
  height: number;
  /** `fitBbox(bbox, width, height - LEGEND_HEIGHT)`. */
  fitted: MercBox;
  /** Radar classes for the map area (width × (height − 104)), or null. Not modified. */
  radar?: Uint8Array | null;
  /** Cloud mask for the map area, or null. */
  clouds?: Uint8Array | null;
  /** Grid for the snow fallback, or null. */
  grid?: GridData | null;
  /** Data time of each layer; null prints "n/a". */
  times: { radar: Date | null; clouds: Date | null; model: Date | null };
  /** Credits EUMETSAT only for "eumetsat". Default "eumetsat". */
  cloudSource?: "eumetsat" | "grid" | "off";
  /** For the HH:MM times. Default "Europe/Warsaw". */
  timeZone?: string;
  title?: string;
  cities?: readonly City[];
  /** Outline rings of `[lon, lat]`; default: assets/podkarpackie.geojson. */
  outline?: readonly (readonly [number, number])[][];
  /** Called once per build with the snow pixel count. */
  log?: (msg: string) => void;
}

export interface ComposedMap extends MapImage {
  /** Snow pixels in the map area after the grid fallback. */
  snowPixels: number;
}

export const FONT_FAMILY = "DejaVu Sans, Helvetica, Arial, sans-serif";

let outlineCache: [number, number][][] | null = null;

/** The voivodeship outline rings (lon/lat) from assets/podkarpackie.geojson. */
export function loadOutline(): [number, number][][] {
  if (outlineCache) return outlineCache;
  const gj = JSON.parse(readFileSync(new URL("../assets/podkarpackie.geojson", import.meta.url), "utf8")) as {
    features: { geometry: { type: string; coordinates: unknown } }[];
  };
  const rings: [number, number][][] = [];
  for (const f of gj.features) {
    const g = f.geometry;
    if (g.type === "Polygon") rings.push(...(g.coordinates as [number, number][][]));
    else if (g.type === "MultiPolygon") for (const p of g.coordinates as [number, number][][][]) rings.push(...p);
  }
  outlineCache = rings;
  return rings;
}

export function escapeXml(s: string): string {
  return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
}

/**
 * "HH:MM" of `d` in `timeZone`. Never throws: an unknown zone (loadConfig
 * rejects those, but callers may pass anything) falls back to UTC.
 */
export function formatHhmm(d: Date, timeZone: string): string {
  const opts = { hour: "2-digit", minute: "2-digit", hourCycle: "h23" } as const;
  try {
    return new Intl.DateTimeFormat("en-GB", { ...opts, timeZone }).format(d);
  } catch {
    return new Intl.DateTimeFormat("en-GB", { ...opts, timeZone: "UTC" }).format(d);
  }
}

/** "HH:MM" of `d` in `timeZone`, or "n/a" for null. */
export function hhmm(d: Date | null, timeZone: string): string {
  return d ? formatHhmm(d, timeZone) : "n/a";
}

const g = (level: number) => level * 17;
/** The 8-bit gray of a 16-gray level (level × 17). */
export const gray = g;

/** One SVG `<text>` (black; `halo` adds a white outline), the text escaped. */
export function svgText(x: number, y: number, size: number, s: string, opts: { anchor?: string; bold?: boolean; halo?: boolean } = {}): string {
  const halo = opts.halo ? ` stroke="#fff" stroke-width="${Math.round(size / 4)}" stroke-linejoin="round" paint-order="stroke"` : "";
  return (
    `<text x="${x.toFixed(1)}" y="${y.toFixed(1)}" font-size="${size}"${opts.bold ? ' font-weight="bold"' : ""}` +
    `${opts.anchor ? ` text-anchor="${opts.anchor}"` : ""} fill="#000"${halo}>${escapeXml(s)}</text>`
  );
}
const text = svgText;

/**
 * Takes the first channel of `channels`-channel `w` × `h` gray pixels,
 * rounds each to the nearest of the 16 grays (multiples of 17) and hashes
 * the result (first 16 hex digits of its SHA-256).
 */
export function quantizeAndHash(data: Uint8Array, channels: number, w: number, h: number): { pixels: Buffer; hash: string } {
  const pixels = Buffer.alloc(w * h);
  for (let i = 0; i < pixels.length; i++) pixels[i] = Math.round(data[i * channels] / 17) * 17;
  const hash = createHash("sha256").update(pixels).digest("hex").slice(0, 16);
  return { pixels, hash };
}

/** Legend swatch box, relative to the top of the legend strip. */
export const SWATCH = { top: 10, w: 36, h: 22 } as const;

/**
 * The 8-bit gray of map-area pixel (x, y) with precipitation class `cls` over
 * cloud (`cloud`) or clear sky: black pattern ink (`patternInk`, anchored to
 * image coordinates) over the cloud/clear gray. Shared by the map and radar
 * pages so both draw clouds, rain, heavy rain and snow alike.
 */
export function precipGray(cls: number, cloud: boolean, x: number, y: number): number {
  return patternInk(cls, x, y) ? g(LEVEL.ink) : cloud ? g(LEVEL.cloud) : g(LEVEL.clear);
}

/** The four precipitation legend entries, in legend order. */
export const PRECIP_SWATCHES: readonly { label: string; cls: number; cloud: boolean }[] = [
  { label: "Clouds", cls: NONE, cloud: true },
  { label: "Rain", cls: RAIN, cloud: false },
  { label: "Heavy rain", cls: HEAVY, cloud: false },
  { label: "Snow", cls: SNOW, cloud: false },
];

/**
 * Paints the `PRECIP_SWATCHES` boxes into the `w` × `h` gray buffer `base`, in
 * one row on the legend strip that starts at `y0` (4 columns of `(w - 24) / 4`
 * from x = 12), framed in black. Patterns use swatch-local coordinates, so each
 * swatch looks the same wherever it is (the snow one shows two whole stars).
 * Returns the entries; their labels go at `12 + k * step + SWATCH.w + 8`.
 */
export function paintPrecipSwatches(base: Buffer, w: number, h: number, y0: number): typeof PRECIP_SWATCHES {
  const step = (w - 24) / 4;
  PRECIP_SWATCHES.forEach((s, k) => {
    const sx = Math.round(12 + k * step);
    const sy = y0 + SWATCH.top;
    for (let y = sy; y < Math.min(h, sy + SWATCH.h); y++) {
      for (let x = sx; x < Math.min(w, sx + SWATCH.w); x++) {
        const edge = y === sy || y === sy + SWATCH.h - 1 || x === sx || x === sx + SWATCH.w - 1;
        base[y * w + x] = edge ? g(LEVEL.ink) : precipGray(s.cls, s.cloud, x - sx, y - sy);
      }
    }
  });
  return PRECIP_SWATCHES;
}

/**
 * Paints the map: gray layers and precipitation patterns, then one SVG (outline, cities, title, legend),
 * quantised to the 16 grays and hashed.
 */
export async function composeMap(input: ComposeInput): Promise<ComposedMap> {
  const { width: w, height: h, fitted } = input;
  const mh = Math.max(1, h - LEGEND_HEIGHT);
  const n = w * mh;
  const tz = input.timeZone ?? "Europe/Warsaw";
  for (const [name, layer] of [["radar", input.radar], ["clouds", input.clouds]] as const) {
    if (layer && layer.length !== n) throw new Error(`${name} layer has ${layer.length} pixels, expected ${n}`);
  }
  const radar = input.radar ? Uint8Array.from(input.radar) : new Uint8Array(n);
  let snowPixels: number;
  if (input.grid) snowPixels = snowFallback(radar, input.grid, fitted, w, mh);
  else snowPixels = radar.reduce((a, c) => a + (c === SNOW ? 1 : 0), 0);
  input.log?.(`map: ${snowPixels} snow pixels`);

  const base = Buffer.alloc(w * h, 255);
  for (let y = 0; y < mh; y++) {
    for (let x = 0; x < w; x++) {
      const i = y * w + x;
      base[i] = precipGray(radar[i], !!input.clouds?.[i], x, y);
    }
  }

  // Legend swatches go straight into the buffer so their grays and patterns are exact.
  const y0 = mh;
  const step = (w - 24) / 4;
  const sw = SWATCH.w;
  const swatches = paintPrecipSwatches(base, w, h, y0);

  const parts: string[] = [];
  // Outline
  const rings = input.outline ?? loadOutline();
  const d = rings
    .map((ring) => ring.map(([lon, lat], k) => {
      const [x, y] = toPx(lon, lat, fitted, w, mh);
      return `${k ? "L" : "M"}${x.toFixed(1)},${y.toFixed(1)}`;
    }).join("") + "Z")
    .join("");
  parts.push(`<path d="${d}" fill="none" stroke="#000" stroke-width="3" stroke-linejoin="round"/>`);
  // Cities
  for (const c of input.cities ?? CITIES) {
    const [x, y] = toPx(c.lon, c.lat, fitted, w, mh);
    if (x < 0 || y < 0 || x >= w || y >= mh) continue;
    parts.push(`<circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="6" fill="#000" stroke="#fff" stroke-width="4" paint-order="stroke"/>`);
    const left = c.label === "left";
    parts.push(text(left ? x - 11 : x + 11, y + 7, 20, c.name, { anchor: left ? "end" : undefined, bold: true, halo: true }));
  }
  // Title
  parts.push(text(12, 34, 28, input.title ?? "Podkarpackie", { bold: true, halo: true }));
  // Legend strip
  parts.push(`<rect x="0" y="${y0}" width="${w}" height="2" fill="#000"/>`);
  swatches.forEach((s, k) => parts.push(text(12 + k * step + sw + 8, y0 + 29, 20, s.label)));
  const t = input.times;
  parts.push(text(12, y0 + 62, 20, `Radar ${hhmm(t.radar, tz)} · Clouds ${hhmm(t.clouds, tz)} · Model ${hhmm(t.model, tz)}`));
  const cloudSource = input.cloudSource ?? "eumetsat";
  const year = (t.clouds ?? t.radar ?? t.model ?? new Date()).getUTCFullYear();
  const credit = ["RainViewer", cloudSource === "eumetsat" ? `© EUMETSAT ${year}` : null, "Open-Meteo.com", "GUGiK/polska-geojson"]
    .filter((x) => x !== null)
    .join(" · ");
  parts.push(text(12, y0 + 92, 18, credit));

  const svg = Buffer.from(
    `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}" font-family="${FONT_FAMILY}">${parts.join("")}</svg>`,
  );
  const { data, info } = await sharp(base, { raw: { width: w, height: h, channels: 1 } })
    .composite([{ input: svg, left: 0, top: 0 }])
    .grayscale()
    .raw()
    .toBuffer({ resolveWithObject: true });
  const { pixels, hash } = quantizeAndHash(data, info.channels, w, h);
  return { pixels, width: w, height: h, hash, snowPixels };
}
