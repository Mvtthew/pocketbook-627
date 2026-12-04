import { LEGEND_HEIGHT } from "./mapgeo.js";
import { radarLegendHeight } from "./radarcompose.js";
import { LIMITS, type PageSpec } from "./state.js";

export const WEATHER_SOURCE_MODES = ["live", "fixture", "off"] as const;
export type WeatherSourceMode = (typeof WEATHER_SOURCE_MODES)[number];

export const MAP_CLOUDS_MODES = ["eumetsat", "grid", "off"] as const;
export type MapCloudsMode = (typeof MAP_CLOUDS_MODES)[number];

/** Map bounding box in degrees: `[lonMin, latMin, lonMax, latMax]`. */
export type BBox = [lonMin: number, latMin: number, lonMax: number, latMax: number];

/** Largest map image in bytes (docs/protocol.md, Device limits). */
export const MAP_MAX_SIDE = 1024;
export const MAP_MAX_BYTES = 786432;
/** Smallest map area above the legend. */
export const MAP_MIN_AREA_HEIGHT = 200;
/**
 * The radar page uses the map size, so the taller of the map legend and the
 * radar legend (taller with `RADAR_CREDITS`) decides the minimum height.
 */
export function mapMinHeight(radarCredits = false): number {
  return Math.max(LEGEND_HEIGHT, radarLegendHeight(radarCredits)) + MAP_MIN_AREA_HEIGHT;
}
/** The minimum with the default settings (no radar credits). */
export const MAP_MIN_HEIGHT = mapMinHeight();
/** RainViewer's free tier keeps 2 h of past frames. */
export const RADAR_HISTORY_MAX_MIN = 120;
/** Latitude limit of Web Mercator, which the map tiles use. */
const MERCATOR_MAX_LAT = 85.0511;

export interface Config {
  /** Bearer token required for POST /api/tiles/:id; undefined leaves POST open. */
  apiToken: string | undefined;
  port: number;
  host: string;
  /** Per-page `refreshSec` overrides from PAGE_REFRESH_SEC, page id -> seconds. */
  pageRefreshSec: Record<string, number>;
  /** Seconds between demo data changes. 0 disables the demo generator. */
  demoIntervalSec: number;
  title: string;
  /** Where the weather and map widgets get their data; `off` leaves both out. */
  weatherSource: WeatherSourceMode;
  weatherLat: number;
  weatherLon: number;
  /** Title of the weather widget, e.g. "Rzeszów, Podkarpackie". */
  weatherLabel: string;
  /** IANA time zone for the weather times, e.g. "Europe/Warsaw". */
  weatherTz: string;
  weatherRefreshSec: number;
  mapRefreshSec: number;
  /** Map (and radar) image size in pixels: each 1-1024, height >= `mapMinHeight(radarCredits)`, width × height <= 786432. */
  mapWidth: number;
  mapHeight: number;
  mapBbox: BBox;
  mapClouds: MapCloudsMode;
  /** Seconds between checks of the RainViewer index (and the cloud slots) for the radar page. */
  radarPollSec: number;
  /** Minutes of radar history in the replay (20-120). */
  radarHistoryMin: number;
  /** `replayFrameMs` / `replayHoldMs` of the radar widget. */
  radarReplayFrameMs: number;
  radarReplayHoldMs: number;
  /** Whether the radar image shows its credits row (RADAR_CREDITS); off gives that row to the map area. */
  radarCredits: boolean;
}

function intFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: number, min: number, max = Infinity): number {
  const raw = env[name];
  if (raw === undefined || raw.trim() === "") return fallback;
  const n = Number(raw);
  if (!Number.isInteger(n) || n < min || n > max) {
    const range = max === Infinity ? `>= ${min}` : `in ${min}..${max}`;
    throw new Error(`${name} must be an integer ${range}, got "${raw}"`);
  }
  return n;
}

function floatFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: number, min: number, max: number): number {
  const raw = env[name];
  if (raw === undefined || raw.trim() === "") return fallback;
  const n = Number(raw);
  if (!Number.isFinite(n) || n < min || n > max) {
    throw new Error(`${name} must be a number in ${min}..${max}, got "${raw}"`);
  }
  return n;
}

const TRUE_WORDS = ["1", "true", "yes", "on"];
const FALSE_WORDS = ["0", "false", "no", "off"];

function boolFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: boolean): boolean {
  const raw = env[name]?.trim().toLowerCase();
  if (raw === undefined || raw === "") return fallback;
  if (TRUE_WORDS.includes(raw)) return true;
  if (FALSE_WORDS.includes(raw)) return false;
  throw new Error(`${name} must be one of ${[...TRUE_WORDS, ...FALSE_WORDS].join(", ")}, got "${env[name]}"`);
}

function enumFromEnv<T extends string>(env: NodeJS.ProcessEnv, name: string, values: readonly T[], fallback: T): T {
  const raw = env[name]?.trim();
  if (raw === undefined || raw === "") return fallback;
  if (!(values as readonly string[]).includes(raw)) {
    throw new Error(`${name} must be one of ${values.join(", ")}, got "${raw}"`);
  }
  return raw as T;
}

function bboxFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: BBox): BBox {
  const raw = env[name];
  if (raw === undefined || raw.trim() === "") return fallback;
  const fail = (why: string): never => {
    throw new Error(`${name} must be lonMin,latMin,lonMax,latMax (${why}), got "${raw}"`);
  };
  const parts = raw.split(",").map((p) => p.trim());
  if (parts.length !== 4 || parts.some((p) => p === "")) fail("4 comma-separated numbers");
  const nums = parts.map(Number);
  if (!nums.every(Number.isFinite)) fail("4 comma-separated numbers");
  const [lonMin, latMin, lonMax, latMax] = nums as BBox;
  if (lonMin < -180 || lonMax > 180) fail("longitudes in -180..180");
  if (latMin < -MERCATOR_MAX_LAT || latMax > MERCATOR_MAX_LAT) fail(`latitudes in -${MERCATOR_MAX_LAT}..${MERCATOR_MAX_LAT}`);
  if (lonMin >= lonMax) fail("lonMin < lonMax");
  if (latMin >= latMax) fail("latMin < latMax");
  return [lonMin, latMin, lonMax, latMax];
}

function timeZoneFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: string): string {
  const tz = env[name]?.trim() || fallback;
  try {
    new Intl.DateTimeFormat("en", { timeZone: tz });
  } catch {
    throw new Error(`${name} must be an IANA time zone such as Europe/Warsaw, got "${tz}"`);
  }
  return tz;
}

const PAGE_ID_RE = /^[A-Za-z0-9_-]{1,64}$/;

/** `PAGE_REFRESH_SEC="map=900,weather=900,overview=60"`: page id -> seconds (10..86400). */
function pageRefreshFromEnv(env: NodeJS.ProcessEnv, name: string): Record<string, number> {
  const raw = env[name];
  const out: Record<string, number> = {};
  if (raw === undefined || raw.trim() === "") return out;
  for (const part of raw.split(",")) {
    const item = part.trim();
    if (item === "") continue;
    const m = /^([^=\s]+)\s*=\s*(\S+)$/.exec(item);
    const n = m ? Number(m[2]) : NaN;
    if (!m || !PAGE_ID_RE.test(m[1]!) || !Number.isInteger(n) || n < LIMITS.minRefreshSec || n > LIMITS.maxRefreshSec) {
      throw new Error(
        `${name} must be a comma-separated list of <page id>=<seconds ${LIMITS.minRefreshSec}..${LIMITS.maxRefreshSec}>, got "${raw}"`,
      );
    }
    out[m[1]!] = n;
  }
  return out;
}

/** The page specs with `refreshSec` replaced from `overrides` (page id -> seconds); other pages are unchanged. */
export function withPageRefresh<T extends PageSpec>(pages: T[], overrides: Record<string, number>): T[] {
  return pages.map((p) => (Object.hasOwn(overrides, p.id) ? { ...p, refreshSec: overrides[p.id] } : p));
}

export function loadConfig(env: NodeJS.ProcessEnv = process.env): Config {
  const mapWidth = intFromEnv(env, "MAP_WIDTH", 734, 1, MAP_MAX_SIDE);
  const mapHeight = intFromEnv(env, "MAP_HEIGHT", 952, 1, MAP_MAX_SIDE);
  const radarCredits = boolFromEnv(env, "RADAR_CREDITS", false);
  const minHeight = mapMinHeight(radarCredits);
  if (mapHeight < minHeight) {
    const legend = minHeight - MAP_MIN_AREA_HEIGHT;
    throw new Error(
      `MAP_HEIGHT must be >= ${minHeight} (the ${legend} px legend plus at least ${MAP_MIN_AREA_HEIGHT} px of map${radarCredits ? ", with RADAR_CREDITS" : ""}), got ${mapHeight}`,
    );
  }
  if (mapWidth * mapHeight > MAP_MAX_BYTES) {
    throw new Error(`MAP_WIDTH x MAP_HEIGHT must be <= ${MAP_MAX_BYTES}, got ${mapWidth}x${mapHeight} = ${mapWidth * mapHeight}`);
  }
  return {
    apiToken: env.API_TOKEN?.trim() || undefined,
    port: intFromEnv(env, "PORT", 8080, 0),
    host: env.HOST?.trim() || "0.0.0.0",
    pageRefreshSec: pageRefreshFromEnv(env, "PAGE_REFRESH_SEC"),
    demoIntervalSec: intFromEnv(env, "DEMO_INTERVAL_SEC", 10, 0),
    title: env.DASHBOARD_TITLE?.trim() || "Demo dashboard",
    weatherSource: enumFromEnv(env, "WEATHER_SOURCE", WEATHER_SOURCE_MODES, "live"),
    weatherLat: floatFromEnv(env, "WEATHER_LAT", 50.04, -90, 90),
    weatherLon: floatFromEnv(env, "WEATHER_LON", 22.0, -180, 180),
    weatherLabel: env.WEATHER_LABEL?.trim() || "Rzeszów, Podkarpackie",
    weatherTz: timeZoneFromEnv(env, "WEATHER_TZ", "Europe/Warsaw"),
    weatherRefreshSec: intFromEnv(env, "WEATHER_REFRESH_SEC", 600, 60),
    mapRefreshSec: intFromEnv(env, "MAP_REFRESH_SEC", 600, 60),
    mapWidth,
    mapHeight,
    mapBbox: bboxFromEnv(env, "MAP_BBOX", [21.1, 49.0, 23.6, 50.85]),
    mapClouds: enumFromEnv(env, "MAP_CLOUDS", MAP_CLOUDS_MODES, "eumetsat"),
    radarPollSec: intFromEnv(env, "RADAR_POLL_SEC", 300, 30),
    radarHistoryMin: intFromEnv(env, "RADAR_HISTORY_MIN", 120, 20, RADAR_HISTORY_MAX_MIN),
    // the device clamps these to 250-5000 and 0-10000 (docs/protocol.md); refuse what it would change
    radarReplayFrameMs: intFromEnv(env, "RADAR_REPLAY_FRAME_MS", 1000, 250, 5000),
    radarReplayHoldMs: intFromEnv(env, "RADAR_REPLAY_HOLD_MS", 2000, 0, 10000),
    radarCredits,
  };
}
