// Map layer sources: RainViewer radar tiles, EUMETView cloud mask and the
// Open-Meteo grid. Every fetch takes an injectable `fetch`, a 15 s timeout and
// a generic User-Agent. Nothing here keeps state except `LayerCache`.

import sharp, { type OverlayOptions } from "sharp";
import { type LonLatBox, type MercBox, tilePx, tileRange } from "./mapgeo.js";

export type FetchFn = typeof globalThis.fetch;

export const USER_AGENT = "pbmonitor-server/0.1";
export const FETCH_TIMEOUT_MS = 15000;
export const RAINVIEWER_INDEX_URL = "https://api.rainviewer.com/public/weather-maps.json";
export const EUMETVIEW_WMS_URL = "https://view.eumetsat.int/geoserver/wms";
/**
 * GetCapabilities of the per-layer virtual service: about 6.5 KB with just
 * `msg_fes:clm` (named `clm` there), instead of ~280 KB for the whole server.
 */
export const EUMETVIEW_CAPS_URL =
  "https://view.eumetsat.int/geoserver/msg_fes/clm/wms?service=WMS&version=1.3.0&request=GetCapabilities";
export const OPEN_METEO_URL = "https://api.open-meteo.com/v1/forecast";
/** RainViewer serves radar up to zoom 7. */
export const RADAR_ZOOM = 7;
export const RADAR_TILE = 512;
/** Grid of Open-Meteo points over the bbox: columns (lon) × rows (lat). */
export const GRID_COLS = 6;
export const GRID_ROWS = 7;

/** A raw RGBA picture, `width` × `height` × 4 bytes. */
export interface RgbaImage {
  rgba: Buffer;
  width: number;
  height: number;
}

/** A layer value and the time of its data. */
export interface Timed<T> {
  data: T;
  time: Date;
}

export interface GridCell {
  /** Requested position (the response snaps to the model grid; cells are matched by order). */
  lon: number;
  lat: number;
  temperature: number;
  precipitation: number;
  rain: number;
  snowfall: number;
  cloudCover: number;
}

export interface GridData {
  cols: number;
  rows: number;
  /** Row-major, south to north, each row west to east. */
  cells: GridCell[];
}

/** Drops an unread body so the connection is freed now, not at GC. */
export async function discard(res: Response): Promise<void> {
  try {
    await res.body?.cancel();
  } catch {
    // already consumed or errored: nothing to free
  }
}

async function get(fetchFn: FetchFn, url: string): Promise<Response> {
  const res = await fetchFn(url, {
    headers: { "User-Agent": USER_AGENT },
    signal: AbortSignal.timeout(FETCH_TIMEOUT_MS),
  });
  if (!res.ok) {
    await discard(res);
    throw new Error(`HTTP ${res.status} from ${new URL(url).host}`);
  }
  return res;
}

async function getImage(fetchFn: FetchFn, url: string): Promise<Buffer> {
  const res = await get(fetchFn, url);
  const type = res.headers.get("content-type") ?? "";
  // A WMS server answers errors with 200 and an XML body.
  if (type && !type.startsWith("image/")) {
    await discard(res);
    throw new Error(`expected an image from ${new URL(url).host}, got ${type}`);
  }
  return Buffer.from(await res.arrayBuffer());
}

// ---------------------------------------------------------------- radar

/**
 * Radar: the newest `radar.past` frame of the RainViewer index, z7 512 px
 * tiles (scheme 2, options `0_1`) stitched, cut to the fitted box and resized
 * to `width` × `height` with the nearest kernel (no blended colours).
 * `time` is the frame time from the index.
 */
export async function fetchRadar(
  fitted: MercBox,
  width: number,
  height: number,
  fetchFn: FetchFn = globalThis.fetch,
): Promise<Timed<RgbaImage>> {
  const index = (await (await get(fetchFn, RAINVIEWER_INDEX_URL)).json()) as {
    host?: unknown;
    radar?: { past?: { time?: unknown; path?: unknown }[] };
  };
  const past = index.radar?.past;
  const frame = Array.isArray(past) ? past[past.length - 1] : undefined;
  if (typeof index.host !== "string" || typeof frame?.path !== "string" || typeof frame.time !== "number") {
    throw new Error("RainViewer index has no radar frame");
  }
  const range = tileRange(RADAR_ZOOM, fitted);
  const nx = range.xMax - range.xMin + 1;
  const ny = range.yMax - range.yMin + 1;
  const tiles: OverlayOptions[] = [];
  for (let y = range.yMin; y <= range.yMax; y++) {
    for (let x = range.xMin; x <= range.xMax; x++) {
      const url = `${index.host}${frame.path}/${RADAR_TILE}/${RADAR_ZOOM}/${x}/${y}/2/0_1.png`;
      const png = await getImage(fetchFn, url);
      // Normalise every tile to 512x512 RGBA before stitching.
      const input = await sharp(png).ensureAlpha().resize(RADAR_TILE, RADAR_TILE, { fit: "fill", kernel: "nearest" }).png().toBuffer();
      tiles.push({ input, left: (x - range.xMin) * RADAR_TILE, top: (y - range.yMin) * RADAR_TILE });
    }
  }
  const mw = nx * RADAR_TILE;
  const mh = ny * RADAR_TILE;
  // composite runs last in a sharp pipeline, so the mosaic is materialised before cutting.
  const mosaic = await sharp({ create: { width: mw, height: mh, channels: 4, background: { r: 0, g: 0, b: 0, alpha: 0 } } })
    .composite(tiles)
    .raw()
    .toBuffer();
  const r = tilePx(range, fitted, RADAR_TILE);
  const left = Math.max(0, Math.min(mw - 1, Math.round(r.left)));
  const top = Math.max(0, Math.min(mh - 1, Math.round(r.top)));
  const cw = Math.max(1, Math.min(mw - left, Math.round(r.width)));
  const ch = Math.max(1, Math.min(mh - top, Math.round(r.height)));
  const rgba = await sharp(mosaic, { raw: { width: mw, height: mh, channels: 4 } })
    .extract({ left, top, width: cw, height: ch })
    .resize(width, height, { fit: "fill", kernel: "nearest" })
    .raw()
    .toBuffer();
  return { data: { rgba, width, height }, time: new Date(frame.time * 1000) };
}

// ---------------------------------------------------------------- clouds

export function eumetviewUrl(fitted: MercBox, width: number, height: number, time?: string): string {
  const bbox = [fitted.minX, fitted.minY, fitted.maxX, fitted.maxY].map((v) => v.toFixed(1)).join(",");
  return (
    `${EUMETVIEW_WMS_URL}?service=WMS&version=1.3.0&request=GetMap&layers=msg_fes:clm&styles=` +
    `&crs=EPSG:3857&bbox=${bbox}&width=${width}&height=${height}&format=image/png` +
    (time ? `&time=${encodeURIComponent(time)}` : "")
  );
}

/**
 * The latest time of the `msg_fes:clm` time dimension in a WMS 1.3.0
 * GetCapabilities document, as the ISO string the server gave (EUMETView
 * sends one interval, `2020-09-01T00:00:00.000Z/2026-12-04T09:30:00.000Z/PT15M`;
 * lists of values and of intervals are handled too). Looks only at the
 * `<Layer>` named `clm` or `msg_fes:clm`; falls back to the `default`
 * attribute. Throws when there is none.
 */
export function latestCloudTime(xml: string): string {
  const name = /<Name>\s*(?:msg_fes:)?clm\s*<\/Name>/.exec(xml);
  if (!name) throw new Error("EUMETView capabilities: no layer msg_fes:clm");
  // The layer's own elements up to the next layer or the end of this one.
  const rest = xml.slice(name.index);
  const end = rest.search(/<\/?Layer[\s>]/);
  const layer = end < 0 ? rest : rest.slice(0, end);
  const dim = /<Dimension\b([^>]*\bname="time"[^>]*)>([^<]*)<\/Dimension>/.exec(layer);
  if (!dim) throw new Error("EUMETView capabilities: msg_fes:clm has no time dimension");
  let best: string | null = null;
  let bestMs = -Infinity;
  for (const item of dim[2].split(",")) {
    const parts = item.trim().split("/");
    // a value, or start/end/period: the end is the latest
    const v = parts.length >= 2 ? parts[1]!.trim() : parts[0]!.trim();
    const ms = Date.parse(v);
    if (Number.isFinite(ms) && ms > bestMs) {
      best = v;
      bestMs = ms;
    }
  }
  if (best === null) {
    const def = /\bdefault="([^"]+)"/.exec(dim[1]);
    if (def && Number.isFinite(Date.parse(def[1]!))) best = def[1]!;
  }
  if (best === null) throw new Error(`EUMETView capabilities: no time in "${dim[2].slice(0, 80)}"`);
  return best;
}

/** Fetches the small per-layer capabilities and returns `latestCloudTime`. */
export async function fetchCloudTime(fetchFn: FetchFn = globalThis.fetch): Promise<string> {
  const res = await get(fetchFn, EUMETVIEW_CAPS_URL);
  return latestCloudTime(await res.text());
}

/** Clouds as RGBA with the time of the satellite slot. */
export interface CloudResult extends Timed<RgbaImage> {
  /** Set when the slot time could not be found: the time is then the fetch time. */
  warning?: string;
}

/**
 * Clouds: the EUMETView `msg_fes:clm` cloud mask for the fitted box at
 * `width` × `height`, as RGBA. The latest slot time comes from
 * GetCapabilities (one small request per call) and is asked for with TIME,
 * so `time` is the data time and an unchanged slot gives the same pixels.
 * When the capabilities fail, GetMap is asked without TIME (the server's
 * default, also the latest slot), `time` is the fetch time (`now()`) and
 * `warning` says why.
 */
export async function fetchClouds(
  fitted: MercBox,
  width: number,
  height: number,
  fetchFn: FetchFn = globalThis.fetch,
  now: () => Date = () => new Date(),
): Promise<CloudResult> {
  let slot: string | null = null;
  let warning: string | undefined;
  try {
    slot = await fetchCloudTime(fetchFn);
  } catch (err) {
    warning = `clouds time unknown (${err instanceof Error ? err.message : String(err)})`;
  }
  const fetchedAt = now();
  const png = await getImage(fetchFn, eumetviewUrl(fitted, width, height, slot ?? undefined));
  const rgba = await sharp(png).ensureAlpha().resize(width, height, { fit: "fill", kernel: "nearest" }).raw().toBuffer();
  const time = slot !== null ? new Date(slot) : fetchedAt;
  return warning ? { data: { rgba, width, height }, time, warning } : { data: { rgba, width, height }, time };
}

// ---------------------------------------------------------------- grid

/** The grid points over the (unfitted) bbox, in request order: south to north, west to east. */
export function gridPoints(bbox: LonLatBox): { lon: number; lat: number }[] {
  const pts: { lon: number; lat: number }[] = [];
  for (let j = 0; j < GRID_ROWS; j++) {
    for (let i = 0; i < GRID_COLS; i++) {
      pts.push({
        lon: +(bbox[0] + ((bbox[2] - bbox[0]) * i) / (GRID_COLS - 1)).toFixed(4),
        lat: +(bbox[1] + ((bbox[3] - bbox[1]) * j) / (GRID_ROWS - 1)).toFixed(4),
      });
    }
  }
  return pts;
}

/** `timeZone` only sets the zone of `current.time`; parseGrid undoes it with `utc_offset_seconds`. */
export function gridUrl(bbox: LonLatBox, timeZone = "Europe/Warsaw"): string {
  const pts = gridPoints(bbox);
  return (
    `${OPEN_METEO_URL}?latitude=${pts.map((p) => p.lat).join(",")}&longitude=${pts.map((p) => p.lon).join(",")}` +
    `&current=temperature_2m,precipitation,rain,snowfall,cloud_cover&timezone=${encodeURIComponent(timeZone)}`
  );
}

function num(v: unknown, what: string): number {
  if (typeof v !== "number" || !Number.isFinite(v)) throw new Error(`grid: ${what} is not a number`);
  return v;
}

/**
 * Parses the Open-Meteo multi-location answer (an array in request order).
 * `time` is the model time: `current.time` (local) shifted by `utc_offset_seconds`.
 */
export function parseGrid(body: unknown, bbox: LonLatBox): Timed<GridData> {
  const pts = gridPoints(bbox);
  if (!Array.isArray(body) || body.length !== pts.length) {
    throw new Error(`grid: expected an array of ${pts.length} locations`);
  }
  let time: Date | null = null;
  const cells = body.map((loc: unknown, k: number): GridCell => {
    const l = loc as { current?: Record<string, unknown>; utc_offset_seconds?: unknown };
    const c = l?.current;
    if (!c || typeof c !== "object") throw new Error(`grid: location ${k} has no current`);
    if (time === null && typeof c.time === "string") {
      const t = Date.parse(`${c.time}Z`) - (typeof l.utc_offset_seconds === "number" ? l.utc_offset_seconds : 0) * 1000;
      if (Number.isFinite(t)) time = new Date(t);
    }
    return {
      lon: pts[k].lon,
      lat: pts[k].lat,
      temperature: num(c.temperature_2m, "temperature_2m"),
      precipitation: num(c.precipitation, "precipitation"),
      rain: num(c.rain, "rain"),
      snowfall: num(c.snowfall, "snowfall"),
      cloudCover: num(c.cloud_cover, "cloud_cover"),
    };
  });
  if (time === null) throw new Error("grid: no current.time");
  return { data: { cols: GRID_COLS, rows: GRID_ROWS, cells }, time };
}

/**
 * Grid: one Open-Meteo call for the 6 × 7 points over the (unfitted) bbox.
 * Open-Meteo counts each location as one call, so this is 42 calls.
 */
export async function fetchGrid(
  bbox: LonLatBox,
  fetchFn: FetchFn = globalThis.fetch,
  timeZone = "Europe/Warsaw",
): Promise<Timed<GridData>> {
  const body = (await (await get(fetchFn, gridUrl(bbox, timeZone))).json()) as unknown;
  return parseGrid(body, bbox);
}

// ---------------------------------------------------------------- cache

/**
 * Last-good cache of one layer. A failed refresh keeps `data`/`time` and
 * records `error` (and since when); a good one clears the error.
 */
export class LayerCache<T> {
  data: T | null = null;
  /** Time of the data (not of the fetch), null before the first success. */
  time: Date | null = null;
  error: string | null = null;
  /** When the current run of errors started. */
  errorSince: Date | null = null;
  /** When the last good refresh happened (`now()`, not the data time). */
  goodAt: Date | null = null;

  async refresh(load: () => Promise<Timed<T>>, now: () => Date = () => new Date()): Promise<boolean> {
    try {
      const r = await load();
      this.data = r.data;
      this.time = r.time;
      this.error = null;
      this.errorSince = null;
      this.goodAt = now();
      return true;
    } catch (err) {
      this.error = err instanceof Error ? err.message : String(err);
      this.errorSince ??= now();
      return false;
    }
  }
}
