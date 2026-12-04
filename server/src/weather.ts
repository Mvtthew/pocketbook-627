/**
 * Current weather from Open-Meteo, turned into a `weather` widget patch
 * (docs/protocol.md, `weather`). Everything here is pure except
 * `fetchForecast`, which takes an injectable `fetch`.
 *
 * Open-Meteo is called with `timezone=<weatherTz>`, so `current.time` and
 * `hourly.time` are already local times without an offset; they are used as
 * they are. `current.precipitation` and `current.snowfall` are sums over the
 * preceding 15 minutes (`current.interval` 900), which the fact labels say.
 */
import type { Config } from "./config.js";
import type { Fact, WidgetPatch } from "./state.js";

const USER_AGENT = "pbmonitor-server/0.1";
const FETCH_TIMEOUT_MS = 15000;

/** Hours of hourly data before and after the current hour. */
const PAST_HOURS = 4;
const FORECAST_HOURS = 5;

const CURRENT_FIELDS = [
  "temperature_2m",
  "cloud_cover",
  "precipitation",
  "rain",
  "showers",
  "snowfall",
  "snow_depth",
  "weather_code",
  "is_day",
];

/** The Open-Meteo forecast URL for the configured place. */
export function forecastUrl(cfg: Pick<Config, "weatherLat" | "weatherLon" | "weatherTz">): string {
  return (
    "https://api.open-meteo.com/v1/forecast" +
    `?latitude=${cfg.weatherLat}&longitude=${cfg.weatherLon}` +
    `&current=${CURRENT_FIELDS.join(",")}` +
    `&hourly=temperature_2m&past_hours=${PAST_HOURS}&forecast_hours=${FORECAST_HOURS}` +
    `&timezone=${encodeURIComponent(cfg.weatherTz)}`
  );
}

const ICONS: [codes: number[], icon: string][] = [
  [[0, 1], "clear"],
  [[2], "partly"],
  [[3], "cloudy"],
  [[45, 48], "fog"],
  [[51, 53, 55], "drizzle"],
  [[56, 57, 66, 67], "sleet"],
  [[61, 63, 65, 80, 81, 82], "rain"],
  [[71, 73, 75, 77, 85, 86], "snow"],
  [[95, 96, 99], "thunder"],
];

/**
 * The device icon for a WMO weather code. A rain or drizzle code with
 * `snowfall > 0`, or a snow code with `rain > 0`, becomes `sleet`. An unknown
 * code gives `""` (no icon). `night` is `isDay === 0`.
 */
export function wmoIcon(
  code: number,
  isDay: number,
  snowfall = 0,
  rain = 0,
): { icon: string; night: boolean } {
  let icon = ICONS.find(([codes]) => codes.includes(code))?.[1] ?? "";
  if ((icon === "rain" || icon === "drizzle") && snowfall > 0) icon = "sleet";
  else if (icon === "snow" && rain > 0) icon = "sleet";
  return { icon, night: isDay === 0 };
}

const CONDITIONS: Record<number, string> = {
  0: "Clear",
  1: "Mainly clear",
  2: "Partly cloudy",
  3: "Overcast",
  45: "Fog",
  48: "Rime fog",
  51: "Light drizzle",
  53: "Drizzle",
  55: "Heavy drizzle",
  56: "Freezing drizzle",
  57: "Heavy freezing drizzle",
  61: "Light rain",
  63: "Rain",
  65: "Heavy rain",
  66: "Freezing rain",
  67: "Heavy freezing rain",
  71: "Light snow",
  73: "Snow",
  75: "Heavy snow",
  77: "Snow grains",
  80: "Light showers",
  81: "Showers",
  82: "Heavy showers",
  85: "Snow showers",
  86: "Heavy snow showers",
  95: "Thunderstorm",
  96: "Thunderstorm, hail",
  99: "Thunderstorm, heavy hail",
};

/** Short English text for a WMO weather code; `""` when unknown. */
export function wmoCondition(code: number): string {
  return CONDITIONS[code] ?? "";
}

const TIME_RE = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}/;

class ForecastError extends Error {
  constructor(msg: string) {
    super(`open-meteo: ${msg}`);
    this.name = "ForecastError";
  }
}

function isObj(v: unknown): v is Record<string, unknown> {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}

function num(o: Record<string, unknown>, key: string, where: string): number {
  const v = o[key];
  if (typeof v !== "number" || !Number.isFinite(v)) throw new ForecastError(`${where}.${key} is not a number`);
  return v;
}

/** A number, or undefined when missing or null (Open-Meteo sends null for no data). */
function optNum(o: Record<string, unknown>, key: string, where: string): number | undefined {
  if (o[key] === undefined || o[key] === null) return undefined;
  return num(o, key, where);
}

function time(v: unknown, where: string): string {
  if (typeof v !== "string" || !TIME_RE.test(v)) throw new ForecastError(`${where} is not a local ISO time`);
  return v;
}

/** `n` with `digits` decimals, without a "-" on a value that rounds to 0. */
function fixed(n: number, digits: number): string {
  const s = n.toFixed(digits);
  return Number(s) === 0 ? (0).toFixed(digits) : s;
}

/**
 * Turns an Open-Meteo forecast response (see `forecastUrl`) into a weather
 * widget patch. Throws when the shape is missing or invalid. Sets no status.
 */
export function parseForecast(json: unknown, cfg: Pick<Config, "weatherLabel">): WidgetPatch {
  if (!isObj(json)) throw new ForecastError("body is not an object");
  const cur = json.current;
  const hourly = json.hourly;
  if (!isObj(cur)) throw new ForecastError("missing current");
  if (!isObj(hourly)) throw new ForecastError("missing hourly");

  const curTime = time(cur.time, "current.time");
  const temp = num(cur, "temperature_2m", "current");
  const code = num(cur, "weather_code", "current");
  const isDay = num(cur, "is_day", "current");
  const clouds = optNum(cur, "cloud_cover", "current");
  const precip = optNum(cur, "precipitation", "current");
  const rain = (optNum(cur, "rain", "current") ?? 0) + (optNum(cur, "showers", "current") ?? 0);
  const snowfall = optNum(cur, "snowfall", "current");
  const snowDepth = optNum(cur, "snow_depth", "current");

  const times = hourly.time;
  const temps = hourly.temperature_2m;
  if (!Array.isArray(times) || !Array.isArray(temps)) throw new ForecastError("hourly.time/temperature_2m are not arrays");
  if (times.length !== temps.length) throw new ForecastError("hourly arrays differ in length");
  if (times.length === 0) throw new ForecastError("hourly is empty");
  const hours = times.map((t, i) => time(t, `hourly.time[${i}]`));
  const values = temps.map((v: unknown, i) => {
    if (typeof v !== "number" || !Number.isFinite(v)) throw new ForecastError(`hourly.temperature_2m[${i}] is not a number`);
    return v;
  });

  const facts: Fact[] = [];
  if (clouds !== undefined) facts.push({ label: "Clouds", value: `${Math.round(clouds)}%` });
  if (precip !== undefined) facts.push({ label: "Precip. 15 min", value: `${fixed(precip, 1)} mm` });
  if (snowfall !== undefined) facts.push({ label: "Snowfall 15 min", value: `${fixed(snowfall, 1)} cm` });
  if (snowDepth !== undefined) facts.push({ label: "Snow depth", value: `${fixed(snowDepth * 100, 0)} cm` });

  const { icon, night } = wmoIcon(code, isDay, snowfall ?? 0, rain);
  const nowIdx = hours.findIndex((h) => h.slice(0, 13) === curTime.slice(0, 13));

  const patch: WidgetPatch = {
    title: cfg.weatherLabel,
    value: fixed(temp, 1),
    unit: "°C",
    icon,
    night,
    condition: wmoCondition(code),
    facts,
    series: [{ values }],
    labels: hours.map((h) => h.slice(11, 13)),
    marks: values.map((v) => `${fixed(v, 0)}°`),
    detail: `Open-Meteo.com · ${curTime.slice(11, 16)}`,
  };
  if (nowIdx >= 0) patch.now = nowIdx;
  return patch;
}

/** Fetches and parses the forecast. Throws on a network, HTTP or shape error. */
export async function fetchForecast(
  cfg: Pick<Config, "weatherLat" | "weatherLon" | "weatherTz" | "weatherLabel">,
  fetch: typeof globalThis.fetch = globalThis.fetch,
): Promise<WidgetPatch> {
  const res = await fetch(forecastUrl(cfg), {
    headers: { "User-Agent": USER_AGENT, Accept: "application/json" },
    signal: AbortSignal.timeout(FETCH_TIMEOUT_MS),
  });
  if (!res.ok) {
    // free the connection now rather than at GC
    await res.body?.cancel().catch(() => {});
    throw new ForecastError(`HTTP ${res.status}`);
  }
  return parseForecast(await res.json(), cfg);
}
