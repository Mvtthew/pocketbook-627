/**
 * Keeps the `weather` and `map` widgets of the store up to date
 * (docs/protocol.md, "Weather and map pages"). Live mode refreshes the
 * Open-Meteo forecast and rebuilds the map on two timers; fixture mode builds
 * both once from `fixtures/` with no network; off mode does nothing.
 *
 * Statuses: `unknown` before the first good data, `ok` after a refresh that
 * worked, `warn` while a refresh fails and older data is shown, `error` when
 * there has been no good data for 60 minutes. The map status is worked out
 * per layer from its LayerCache: `warn` while any used layer is failing,
 * `error` when a failing layer has had no good data for 60 minutes; never
 * `unknown` once an image is published. A timer callback never throws.
 *
 * The Open-Meteo grid is a `GridFeed` shared with the radar (radarsource.ts),
 * and `layersStatus` gives both the same status rules.
 */
import { readFileSync } from "node:fs";
import type { Config } from "./config.js";
import {
  classifyClouds,
  classifyRadar,
  composeMap,
  formatHhmm,
  gridCloudMask,
  syntheticLayers,
  type ComposeInput,
  type ComposedMap,
} from "./mapcompose.js";
import { fitBbox, LEGEND_HEIGHT, type LonLatBox } from "./mapgeo.js";
import { fetchClouds, fetchGrid, fetchRadar, LayerCache, parseGrid, type FetchFn, type GridData } from "./mapsources.js";
import type { MapImage } from "./server.js";
import type { Store, WidgetPatch } from "./state.js";
import { fetchForecast, parseForecast } from "./weather.js";

export const WEATHER_ID = "weather";
export const MAP_ID = "map";
export const WEATHER_PAGE = { id: "weather", title: "Weather", cols: 1, rows: 1, refreshSec: 900 } as const;
export const MAP_PAGE = { id: "map", title: "Weather map", cols: 1, rows: 1, refreshSec: 900 } as const;
export const RADAR_PAGE = { id: "radar", title: "Radar", cols: 1, rows: 1, refreshSec: 300 } as const;
/** No good data for this long: status `error`. */
export const STALE_MS = 60 * 60 * 1000;
/**
 * The Open-Meteo grid is 42 locations, which Open-Meteo bills as 42 calls,
 * so it is fetched at most this often whatever MAP_REFRESH_SEC is; map
 * builds in between reuse the cached grid. Failed attempts count too.
 */
export const GRID_MIN_INTERVAL_MS = 900 * 1000;

export type WeatherConfig = Pick<
  Config,
  | "weatherSource"
  | "weatherLat"
  | "weatherLon"
  | "weatherLabel"
  | "weatherTz"
  | "weatherRefreshSec"
  | "mapRefreshSec"
  | "mapWidth"
  | "mapHeight"
  | "mapBbox"
  | "mapClouds"
>;

export interface WeatherDeps {
  /** Used for every outbound request (live mode only). */
  fetch?: FetchFn;
  now?: () => Date;
  log?: (msg: string) => void;
  /** Folder with the fixture files; default `../fixtures/` next to this file. */
  fixturesDir?: URL;
  /** The shared Open-Meteo grid; default: a new one (`createGridFeed`). */
  grid?: GridFeed;
}

/**
 * The Open-Meteo grid shared by the map and the radar: one cache, fetched at
 * most every GRID_MIN_INTERVAL_MS (failed attempts count too) whoever asks.
 */
export interface GridFeed {
  cache: LayerCache<GridData>;
  /** Fetches the grid unless the last attempt was under 15 min ago; joins a fetch in flight. Never throws. */
  refresh(): Promise<void>;
}

export function createGridFeed(
  cfg: Pick<Config, "mapBbox" | "weatherTz">,
  deps: Pick<WeatherDeps, "fetch" | "now" | "log"> = {},
): GridFeed {
  const now = deps.now ?? (() => new Date());
  const log = deps.log ?? (() => {});
  const fetchFn = deps.fetch ?? globalThis.fetch;
  const cache = new LayerCache<GridData>();
  let triedAt: Date | null = null;
  let inFlight: Promise<void> | null = null;
  const refresh = (): Promise<void> => {
    if (inFlight) return inFlight;
    if (triedAt !== null && now().getTime() - triedAt.getTime() < GRID_MIN_INTERVAL_MS) return Promise.resolve();
    triedAt = now();
    inFlight = (async () => {
      try {
        if (!(await cache.refresh(() => fetchGrid(cfg.mapBbox as LonLatBox, fetchFn, cfg.weatherTz), now))) {
          log(`grid: Open-Meteo failed: ${cache.error}`);
        }
      } finally {
        inFlight = null;
      }
    })();
    return inFlight;
  };
  return { cache, refresh };
}

export interface LayersStatusInput {
  /** The layers drawn, by name; a layer with `error` set is failing. */
  layers: readonly (readonly [string, LayerCache<unknown>])[];
  /** Whether an image has been published. */
  hasImage: boolean;
  /** When the last image was composed. */
  builtAt: Date | null;
  /** The last compose failed. */
  buildFailed: boolean;
  /** Name of the compose step in `detail`, e.g. "map build". */
  buildName?: string;
  startedAt: Date;
  now: Date;
  tz: string;
  /** Appended to `detail` and makes the status at least `warn` (e.g. the clouds time warning). */
  extraWarning?: string | null;
}

/**
 * Status of an image built from layers (the map, the radar), see the file
 * comment. A layer that never loaded counts from its first failure.
 */
export function layersStatus(i: LayersStatusInput): { status: "ok" | "warn" | "error" | "unknown"; detail: string } {
  const t = i.now.getTime();
  const failing = i.layers.filter(([, c]) => c.error !== null);
  const problems = failing.map(([n]) => n);
  if (i.buildFailed) problems.push(i.buildName ?? "map build");
  let detail = problems.length ? `${problems.join(", ")} failed` : "";
  if (!i.hasImage) {
    return { status: t - i.startedAt.getTime() >= STALE_MS ? "error" : "unknown", detail };
  }
  const lastGood = (c: LayerCache<unknown>) => c.goodAt ?? c.errorSince ?? i.startedAt;
  // "error" = no good data for 60 min: every layer it draws has failed for that long.
  // One stale layer while another still refreshes is only "warn".
  const stale =
    i.layers.every(([, c]) => c.error !== null && t - lastGood(c).getTime() >= STALE_MS) ||
    (i.buildFailed && i.builtAt !== null && t - i.builtAt.getTime() >= STALE_MS);
  // since when: the oldest good data among the failing parts
  const since = [...failing.map(([, c]) => c.goodAt), ...(i.buildFailed ? [i.builtAt] : [])]
    .filter((d): d is Date => d !== null)
    .sort((a, b) => a.getTime() - b.getTime())[0];
  if (since) detail += `, data from ${hhmm(since, i.tz)}`;
  if (i.extraWarning) detail = detail ? `${detail}; ${i.extraWarning}` : i.extraWarning;
  const status = stale ? "error" : problems.length || i.extraWarning ? "warn" : "ok";
  return { status, detail };
}

export interface WeatherSource {
  stop: () => void;
  /** For `ServerOptions.mapImage`. */
  mapImage: () => MapImage | undefined | "off";
  /** Resolves (never rejects) after the first weather refresh and map build have finished. */
  ready: Promise<void>;
  /** One weather refresh now (live mode); never throws. */
  refreshWeather: () => Promise<void>;
  /** One map build now (live mode); never throws. */
  refreshMap: () => Promise<void>;
  /** The Open-Meteo grid, shared with the radar. */
  grid: GridFeed;
}

/** The pages the weather source adds after the demo pages; none when off. */
export function weatherPages(cfg: Pick<Config, "weatherSource">): { id: string; title: string; cols: number; rows: number; refreshSec: number }[] {
  return cfg.weatherSource === "off" ? [] : [{ ...WEATHER_PAGE }, { ...MAP_PAGE }, { ...RADAR_PAGE }];
}

const hhmm = formatHhmm;

function errText(err: unknown): string {
  return err instanceof Error ? err.message : String(err);
}

export function startWeather(store: Store, cfg: WeatherConfig, deps: WeatherDeps = {}): WeatherSource {
  const now = deps.now ?? (() => new Date());
  const log = deps.log ?? (() => {});
  const fetchFn = deps.fetch ?? globalThis.fetch;
  const fixturesDir = deps.fixturesDir ?? new URL("../fixtures/", import.meta.url);
  const gridFeed = deps.grid ?? createGridFeed(cfg, { fetch: fetchFn, now, log });

  if (cfg.weatherSource === "off") {
    const noop = async () => {};
    return { stop: () => {}, mapImage: () => "off", ready: Promise.resolve(), refreshWeather: noop, refreshMap: noop, grid: gridFeed };
  }

  const W = cfg.mapWidth;
  const H = cfg.mapHeight;
  const MH = Math.max(1, H - LEGEND_HEIGHT);
  const bbox = cfg.mapBbox as LonLatBox;
  const fitted = fitBbox(bbox, W, MH);
  const tz = cfg.weatherTz;
  const startedAt = now();
  let image: ComposedMap | undefined;

  store.update({
    [WEATHER_ID]: { page: WEATHER_PAGE.id, type: "weather", title: cfg.weatherLabel, value: "--", status: "unknown" },
    [MAP_ID]: { page: MAP_PAGE.id, type: "map", title: "Weather map", status: "unknown", width: W, height: H },
  });

  /** Status after a failure: warn with data younger than 60 min, error past that, unknown before. */
  const failStatus = (lastGood: Date | null): "warn" | "error" | "unknown" => {
    const since = lastGood ?? startedAt;
    if (now().getTime() - since.getTime() >= STALE_MS) return "error";
    return lastGood ? "warn" : "unknown";
  };

  /** Publishes a built image: `src` only when the hash changed. */
  const publishMap = (img: ComposedMap, extra: WidgetPatch | (() => WidgetPatch)): void => {
    const changed = !image || image.hash !== img.hash;
    image = img;
    // a function is called after `image` is set, so the status sees the published image
    const patch: WidgetPatch = { ...(typeof extra === "function" ? extra() : extra) };
    if (changed) patch.src = `/api/map.gray?v=${img.hash}`;
    store.update({ [MAP_ID]: patch });
  };

  const composeLog = (msg: string) => log(msg);

  // ------------------------------------------------------------ fixture mode
  if (cfg.weatherSource === "fixture") {
    const readJson = (name: string): unknown => JSON.parse(readFileSync(new URL(name, fixturesDir), "utf8"));
    const ready = (async () => {
      try {
        const patch = parseForecast(readJson("open-meteo-forecast.json"), cfg);
        store.update({ [WEATHER_ID]: { ...patch, status: "ok" } });
      } catch (err) {
        log(`weather fixture failed: ${errText(err)}`);
      }
      try {
        const grid = parseGrid(readJson("open-meteo-grid.json"), bbox);
        const syn = syntheticLayers(fitted, W, MH);
        const clouds =
          cfg.mapClouds === "eumetsat" ? syn.clouds
          : cfg.mapClouds === "grid" ? gridCloudMask(grid.data, fitted, W, MH)
          : null;
        const img = await composeMap({
          width: W,
          height: H,
          fitted,
          radar: syn.radar,
          clouds,
          grid: grid.data,
          times: {
            radar: syn.times.radar,
            clouds: cfg.mapClouds === "eumetsat" ? syn.times.clouds : cfg.mapClouds === "grid" ? grid.time : null,
            model: grid.time,
          },
          cloudSource: cfg.mapClouds,
          timeZone: tz,
          log: composeLog,
        });
        publishMap(img, { status: "ok", detail: "fixture data" });
      } catch (err) {
        log(`map fixture failed: ${errText(err)}`);
      }
    })();
    const noop = async () => {};
    return { stop: () => {}, mapImage: () => image, ready, refreshWeather: noop, refreshMap: noop, grid: gridFeed };
  }

  // ------------------------------------------------------------ live mode
  let weatherGood: Date | null = null;
  let weatherBusy = false;
  const refreshWeather = async (): Promise<void> => {
    if (weatherBusy) return;
    weatherBusy = true;
    try {
      const patch = await fetchForecast(cfg, fetchFn);
      weatherGood = now();
      store.update({ [WEATHER_ID]: { ...patch, status: "ok" } });
    } catch (err) {
      log(`weather: Open-Meteo failed: ${errText(err)}`);
      try {
        const status = failStatus(weatherGood);
        const detail = weatherGood ? `Open-Meteo failed, data from ${hhmm(weatherGood, tz)}` : "Open-Meteo failed";
        store.update({ [WEATHER_ID]: { status, detail } });
      } catch (err2) {
        log(`weather: ${errText(err2)}`);
      }
    } finally {
      weatherBusy = false;
    }
  };

  const radar = new LayerCache<Uint8Array>();
  const clouds = new LayerCache<Uint8Array>();
  const grid = gridFeed.cache;
  /** The layers this configuration draws; their caches decide the map status. */
  const layers: [string, LayerCache<unknown>][] = [
    ["radar", radar],
    ["grid", grid],
    ...(cfg.mapClouds === "eumetsat" ? [["clouds", clouds] as [string, LayerCache<unknown>]] : []),
  ];
  /** Set when the last cloud fetch worked but had no slot time. */
  let cloudWarning: string | null = null;
  /** When the last image was composed. */
  let builtAt: Date | null = null;
  let mapBusy = false;

  /** Map status from the layer caches (and a failed compose): see `layersStatus`. */
  const mapStatus = (buildFailed: boolean): WidgetPatch =>
    layersStatus({
      layers,
      hasImage: image !== undefined,
      builtAt,
      buildFailed,
      startedAt,
      now: now(),
      tz,
      extraWarning: cloudWarning && clouds.error === null ? cloudWarning : null,
    });

  const refreshMap = async (): Promise<void> => {
    if (mapBusy) return;
    mapBusy = true;
    try {
      // One after another: radar is 1 index + 4 tiles, far below RainViewer's 100 requests/IP/min.
      // A failed layer is retried at the next MAP_REFRESH_SEC (>= 60 s), never sooner;
      // the grid not before GRID_MIN_INTERVAL_MS after its last attempt.
      const step = async (name: string, p: Promise<boolean>, cache: LayerCache<unknown>) => {
        if (!(await p)) log(`map: ${name} failed: ${cache.error}`);
      };
      await step(
        "radar",
        radar.refresh(async () => {
          const r = await fetchRadar(fitted, W, MH, fetchFn);
          return { data: classifyRadar(r.data.rgba), time: r.time };
        }, now),
        radar,
      );
      await gridFeed.refresh(); // shared with the radar; logs its own failures
      if (cfg.mapClouds === "eumetsat") {
        await step(
          "clouds",
          clouds.refresh(async () => {
            const c = await fetchClouds(fitted, W, MH, fetchFn, now);
            cloudWarning = c.warning ?? null;
            if (c.warning) log(`map: ${c.warning}`);
            return { data: classifyClouds(c.data.rgba), time: c.time };
          }, now),
          clouds,
        );
      }
      const cloudMask =
        cfg.mapClouds === "eumetsat" ? clouds.data
        : cfg.mapClouds === "grid" && grid.data ? gridCloudMask(grid.data, fitted, W, MH)
        : null;
      const cloudTime = cfg.mapClouds === "eumetsat" ? clouds.time : cfg.mapClouds === "grid" ? grid.time : null;

      const anyData = radar.data !== null || grid.data !== null || cloudMask !== null;
      let img: ComposedMap | undefined;
      if (anyData) {
        const input: ComposeInput = {
          width: W,
          height: H,
          fitted,
          radar: radar.data,
          clouds: cloudMask,
          grid: grid.data,
          times: { radar: radar.time, clouds: cloudTime, model: grid.time },
          cloudSource: cfg.mapClouds,
          timeZone: tz,
          log: composeLog,
        };
        img = await composeMap(input);
        builtAt = now();
      }
      if (img) publishMap(img, () => mapStatus(false));
      else store.update({ [MAP_ID]: mapStatus(false) });
    } catch (err) {
      log(`map: build failed: ${errText(err)}`);
      try {
        store.update({ [MAP_ID]: mapStatus(true) });
      } catch (err2) {
        log(`map: ${errText(err2)}`);
      }
    } finally {
      mapBusy = false;
    }
  };

  const weatherTimer = setInterval(() => void refreshWeather(), cfg.weatherRefreshSec * 1000);
  const mapTimer = setInterval(() => void refreshMap(), cfg.mapRefreshSec * 1000);
  weatherTimer.unref();
  mapTimer.unref();
  const ready = Promise.all([refreshWeather(), refreshMap()]).then(() => {});

  return {
    stop: () => {
      clearInterval(weatherTimer);
      clearInterval(mapTimer);
    },
    mapImage: () => image,
    ready,
    refreshWeather,
    refreshMap,
    grid: gridFeed,
  };
}
