/**
 * Keeps the `radar` widget of the store up to date (docs/protocol.md,
 * "Weather, map and radar pages"): the still image (GET /api/radar.gray) and
 * the replay strip (GET /api/radar/replay.gray).
 *
 * Live mode polls the RainViewer index every RADAR_POLL_SEC and fetches tiles
 * only for frames it does not hold yet; with MAP_CLOUDS=eumetsat it reads the
 * EUMETView capabilities every poll and fetches GetMap only for cloud slots it
 * does not hold. The wind (and the grid clouds) come from the Open-Meteo grid
 * shared with the map (`GridFeed`, at most every 15 min). Whenever the frame
 * set or an input of a frame changes, every frame of the ring is composed
 * again: each replay frame carries its offset from the newest frame and its
 * progress dot, so a new frame changes them all.
 *
 * Fixture mode builds 4 frames from fixtures/ with no network; off mode does
 * nothing. Statuses as for the map (`layersStatus`). A timer callback never throws.
 */
import { readFileSync } from "node:fs";
import type { Config } from "./config.js";
import { classifyClouds, classifyRadar, gridCloudMask, syntheticLayers } from "./mapcompose.js";
import { fitBbox, type LonLatBox } from "./mapgeo.js";
import {
  cloudSlotFor,
  fetchCloudTime,
  fetchClouds,
  fetchRadarFrame,
  fetchRadarIndex,
  LayerCache,
  parseGrid,
  type FetchFn,
  type GridData,
} from "./mapsources.js";
import { DEFAULT_PRECIP_TYPE, type PrecipTypeSource } from "./precip.js";
import { composeRadar, radarLegendHeight } from "./radarcompose.js";
import { packGray4, packLayers, RADAR_HISTORY_MAX_FRAMES, RadarHistory, unpackLayers, type RadarFrame } from "./radarhistory.js";
import type { MapImage, ReplayStrip } from "./server.js";
import type { Store, WidgetPatch } from "./state.js";
import { layersStatus, RADAR_PAGE, type GridFeed } from "./weathersource.js";
import { streamlines, windField, windSummary, windSvg } from "./wind.js";

export const RADAR_ID = "radar";
/** At most this many new radar frames are fetched per poll (4 tiles each; RainViewer allows 100 requests/IP/min). */
export const RADAR_MAX_NEW_FRAMES = 20;
/** At most this many cloud slots are fetched per poll (2 h of 15-min slots is 9). */
export const CLOUD_BACKFILL_MAX = 9;
/** Frame `k` of the fixture is the synthetic radar shifted by k × this (px), so the replay visibly moves. */
export const FIXTURE_SHIFT = [12, -6] as const;

export type RadarConfig = Pick<
  Config,
  | "weatherSource"
  | "weatherTz"
  | "mapWidth"
  | "mapHeight"
  | "mapBbox"
  | "mapClouds"
  | "radarPollSec"
  | "radarHistoryMin"
  | "radarReplayFrameMs"
  | "radarReplayHoldMs"
  | "radarCredits"
>;

export interface RadarDeps {
  /** The Open-Meteo grid shared with the map (`WeatherSource.grid`). */
  grid: GridFeed;
  /** Used for every outbound request (live mode only). */
  fetch?: FetchFn;
  now?: () => Date;
  log?: (msg: string) => void;
  /** Folder with the fixture files; default `../fixtures/` next to this file. */
  fixturesDir?: URL;
  /** Precipitation-type step; default `DEFAULT_PRECIP_TYPE`. */
  precip?: PrecipTypeSource;
}

export interface RadarSource {
  stop: () => void;
  /** For `ServerOptions.radarImage`. */
  image: () => MapImage | undefined | "off";
  /** For `ServerOptions.replay`. */
  replay: () => ReplayStrip | undefined | "off";
  /** Resolves (never rejects) after the first poll (fixture mode: after all frames are built). */
  ready: Promise<void>;
  /** One poll now (live mode); never throws. */
  poll: () => Promise<void>;
}

/** The inputs of one frame before composition. */
interface RawFrame {
  time: Date;
  /** `packLayers(classes, clouds)` of the map area. */
  layers: Uint8Array;
  cloudTime: Date | null;
}

function errText(err: unknown): string {
  return err instanceof Error ? err.message : String(err);
}

/** `src` moved by (dx, dy) px; uncovered pixels are 0. */
export function shiftLayer(src: Uint8Array, w: number, h: number, dx: number, dy: number): Uint8Array {
  const out = new Uint8Array(w * h);
  for (let y = 0; y < h; y++) {
    const sy = y - dy;
    if (sy < 0 || sy >= h) continue;
    for (let x = 0; x < w; x++) {
      const sx = x - dx;
      if (sx >= 0 && sx < w) out[y * w + x] = src[sy * w + sx]!;
    }
  }
  return out;
}

export function startRadar(store: Store, cfg: RadarConfig, deps: RadarDeps): RadarSource {
  if (cfg.weatherSource === "off") {
    return { stop: () => {}, image: () => "off", replay: () => "off", ready: Promise.resolve(), poll: async () => {} };
  }
  const now = deps.now ?? (() => new Date());
  const log = deps.log ?? (() => {});
  const fetchFn = deps.fetch ?? globalThis.fetch;
  const fixturesDir = deps.fixturesDir ?? new URL("../fixtures/", import.meta.url);
  const precip = deps.precip ?? DEFAULT_PRECIP_TYPE;
  const gridFeed = deps.grid;

  const W = cfg.mapWidth;
  const H = cfg.mapHeight;
  const MH = Math.max(1, H - radarLegendHeight(cfg.radarCredits));
  const N = W * MH;
  const bbox = cfg.mapBbox as LonLatBox;
  const fitted = fitBbox(bbox, W, MH);
  const tz = cfg.weatherTz;
  const windowMs = cfg.radarHistoryMin * 60 * 1000;
  const startedAt = now();

  const history = new RadarHistory({ windowMs, maxFrames: RADAR_HISTORY_MAX_FRAMES });
  let still: MapImage | undefined;
  let publishedSrc: string | undefined;
  let publishedReplay: string | undefined;
  let builtAt: Date | null = null;

  store.update({
    [RADAR_ID]: {
      page: RADAR_PAGE.id,
      type: "map",
      title: RADAR_PAGE.title,
      status: "unknown",
      width: W,
      height: H,
      replayFrameMs: cfg.radarReplayFrameMs,
      replayHoldMs: cfg.radarReplayHoldMs,
    },
  });

  // ------------------------------------------------------------ wind (once per grid)
  let wind: { grid: GridData | null; svg: string; summary: string; key: number } = { grid: null, svg: "", summary: "", key: 0 };
  const windFor = (g: GridData | null) => {
    if (g !== wind.grid) {
      const svg = g ? windSvg(streamlines(windField(g, fitted, W, MH), W, MH)) : "";
      wind = { grid: g, svg, summary: g ? windSummary(g) : "", key: wind.key + 1 };
    }
    return wind;
  };
  let composedWindKey = -1;

  /** Frames within the window of the newest and at most RADAR_HISTORY_MAX_FRAMES, oldest first (as RadarHistory keeps them). */
  const prune = (raws: RawFrame[]): RawFrame[] => {
    const byTime = new Map<number, RawFrame>();
    for (const r of raws) byTime.set(r.time.getTime(), r);
    let list = [...byTime.values()].sort((a, b) => a.time.getTime() - b.time.getTime());
    const newest = list[list.length - 1];
    if (newest) list = list.filter((r) => r.time.getTime() >= newest.time.getTime() - windowMs);
    return list.slice(Math.max(0, list.length - RADAR_HISTORY_MAX_FRAMES));
  };

  /** Composes every replay frame and the still from `raws`, then swaps them in at once. */
  const rebuild = async (raws: RawFrame[], grid: GridData | null, gridTime: Date | null): Promise<void> => {
    const list = prune(raws);
    const wd = windFor(grid);
    const newest = list[list.length - 1];
    if (!newest) return;
    const base = {
      width: W,
      height: H,
      fitted,
      windSvg: wd.svg,
      windSummary: wd.summary,
      timeZone: tz,
      cloudSource: cfg.mapClouds,
      historyMin: cfg.radarHistoryMin,
      credits: cfg.radarCredits,
      hasReplay: list.length >= 2, // the same rule as the replay strip (RadarHistory.strip)
    };
    const frames: RadarFrame[] = [];
    let newStill: MapImage | undefined;
    for (let i = 0; i < list.length; i++) {
      const r = list[i]!;
      const { classes, clouds } = unpackLayers(r.layers);
      const input = {
        ...base,
        classes,
        clouds: cfg.mapClouds === "off" ? null : clouds,
        times: { radar: r.time, clouds: r.cloudTime, wind: gridTime },
      };
      const img = await composeRadar({ ...input, replay: { index: i, count: list.length, newest: newest.time } });
      const frame: RadarFrame = { time: r.time, layers: r.layers, cloudTime: r.cloudTime, packed: packGray4(img.pixels) };
      if (r === newest) {
        newStill = await composeRadar(input);
        frame.still = newStill.pixels;
      }
      frames.push(frame);
    }
    history.replaceAll(frames);
    still = newStill;
    composedWindKey = wd.key;
    builtAt = now();
  };

  /** Publishes `src`/`replaySrc` when they changed, together with `status` in one patch. */
  const publish = (status: WidgetPatch): void => {
    const patch: WidgetPatch = { ...status };
    if (still) {
      const src = `/api/radar.gray?v=${still.hash}`;
      if (src !== publishedSrc) patch.src = publishedSrc = src;
    }
    const strip = history.strip();
    const replaySrc = strip ? `/api/radar/replay.gray?v=${strip.hash}` : "";
    if (replaySrc !== (publishedReplay ?? "")) patch.replaySrc = publishedReplay = replaySrc;
    store.update({ [RADAR_ID]: patch });
  };

  const image = () => still;
  const replay = (): ReplayStrip | undefined => {
    const s = history.strip();
    return s ? { ...s, width: W, height: H } : undefined;
  };

  // ------------------------------------------------------------ fixture mode
  if (cfg.weatherSource === "fixture") {
    const read = (name: string) => readFileSync(new URL(name, fixturesDir));
    const ready = (async () => {
      try {
        const grid = parseGrid(JSON.parse(read("open-meteo-grid.json").toString("utf8")), bbox);
        const index = await fetchRadarIndex(async () =>
          new Response(new Uint8Array(read("rainviewer-index.json")), { headers: { "content-type": "application/json" } }),
        );
        const syn = syntheticLayers(fitted, W, MH);
        const clouds =
          cfg.mapClouds === "eumetsat" ? syn.clouds
          : cfg.mapClouds === "grid" ? gridCloudMask(grid.data, fitted, W, MH)
          : null;
        const cloudTime = cfg.mapClouds === "eumetsat" ? syn.times.clouds : cfg.mapClouds === "grid" ? grid.time : null;
        const raws = index.frames.map((f, k): RawFrame => {
          const moved = shiftLayer(syn.radar, W, MH, k * FIXTURE_SHIFT[0], k * FIXTURE_SHIFT[1]);
          const classes = precip.refine(moved, { time: f.time, grid: grid.data, fitted, w: W, h: MH });
          return { time: f.time, layers: packLayers(classes, clouds, N), cloudTime };
        });
        await rebuild(raws, grid.data, grid.time);
        publish({ status: "ok", detail: "fixture data" });
      } catch (err) {
        log(`radar fixture failed: ${errText(err)}`);
      }
    })();
    return { stop: () => {}, image, replay, ready, poll: async () => {} };
  }

  // ------------------------------------------------------------ live mode
  const radarCache = new LayerCache<true>();
  const cloudsCache = new LayerCache<true>();
  const layers: [string, LayerCache<unknown>][] = [
    ["radar", radarCache],
    ["grid", gridFeed.cache],
    ...(cfg.mapClouds === "eumetsat" ? [["clouds", cloudsCache] as [string, LayerCache<unknown>]] : []),
  ];
  /** EUMETView cloud masks by slot (ISO time), pruned to the slots the ring uses. */
  const cloudMasks = new Map<string, Uint8Array>();
  /** The newest slot time of the last good capabilities. */
  let latestCloud: string | null = null;
  /** The cloud mask each frame (by time) was packed with. */
  const usedMask = new Map<number, Uint8Array | null>();
  let gridMask: { grid: GridData | null; mask: Uint8Array | null } = { grid: null, mask: null };
  let busy = false;

  const status = (buildFailed: boolean): WidgetPatch =>
    layersStatus({
      layers,
      hasImage: still !== undefined,
      builtAt,
      buildFailed,
      buildName: "radar build",
      startedAt,
      now: now(),
      tz,
    });

  /** The cloud mask and its time for a frame at `time`; the nearest held slot when its own is missing. */
  const cloudsFor = (time: Date, grid: GridData | null, gridTime: Date | null): { mask: Uint8Array | null; time: Date | null } => {
    if (cfg.mapClouds === "grid") {
      if (gridMask.grid !== grid) gridMask = { grid, mask: grid ? gridCloudMask(grid, fitted, W, MH) : null };
      return { mask: gridMask.mask, time: gridMask.mask ? gridTime : null };
    }
    if (cfg.mapClouds !== "eumetsat" || latestCloud === null || cloudMasks.size === 0) return { mask: null, time: null };
    const want = cloudSlotFor(time, latestCloud);
    let slot = want;
    if (!cloudMasks.has(want)) {
      const t = Date.parse(want);
      slot = [...cloudMasks.keys()].sort((a, b) => Math.abs(Date.parse(a) - t) - Math.abs(Date.parse(b) - t))[0]!;
    }
    return { mask: cloudMasks.get(slot)!, time: new Date(slot) };
  };

  const poll = async (): Promise<void> => {
    if (busy) return;
    busy = true;
    try {
      await gridFeed.refresh(); // shared with the map: at most every 15 min
      const grid = gridFeed.cache.data;
      const gridTime = gridFeed.cache.time;

      // 1. radar: only frames not held yet, oldest first
      const fresh: { time: Date; classes: Uint8Array }[] = [];
      const radarOk = await radarCache.refresh(async () => {
        const index = await fetchRadarIndex(fetchFn);
        const newestTime = index.frames[index.frames.length - 1]!.time;
        const from = newestTime.getTime() - windowMs;
        let want = index.frames.filter((f) => f.time.getTime() >= from && !history.has(f.time));
        if (want.length > RADAR_MAX_NEW_FRAMES) want = want.slice(want.length - RADAR_MAX_NEW_FRAMES); // the rest next poll
        for (const f of want) {
          const rgba = await fetchRadarFrame(index.host, f.path, fitted, W, MH, fetchFn);
          const classes = precip.refine(classifyRadar(rgba.rgba), { time: f.time, grid, fitted, w: W, h: MH });
          fresh.push({ time: f.time, classes });
        }
        return { data: true, time: newestTime };
      }, now);
      if (!radarOk) log(`radar: RainViewer failed: ${radarCache.error}`);

      const times = prune([
        ...history.frames().map((f) => ({ time: f.time, layers: f.layers, cloudTime: f.cloudTime })),
        ...fresh.map((f) => ({ time: f.time, layers: new Uint8Array(0), cloudTime: null })),
      ]).map((r) => r.time);

      // 2. clouds: the capabilities every poll, GetMap only for slots not held
      if (cfg.mapClouds === "eumetsat") {
        const cloudsOk = await cloudsCache.refresh(async () => {
          latestCloud = await fetchCloudTime(fetchFn);
          const slots = [...new Set(times.map((t) => cloudSlotFor(t, latestCloud!)))].sort();
          // newest first, so a failing slot never keeps the newest one from being fetched
          const missing = slots.filter((s) => !cloudMasks.has(s)).reverse().slice(0, CLOUD_BACKFILL_MAX);
          let lastErr: unknown = null;
          let got = 0;
          for (const slot of missing) {
            try {
              const c = await fetchClouds(fitted, W, MH, fetchFn, now, slot);
              cloudMasks.set(slot, classifyClouds(c.data.rgba));
              got++;
            } catch (err) {
              lastErr = err;
              log(`radar: clouds ${slot} failed: ${errText(err)}`);
            }
          }
          if (got === 0 && lastErr !== null) throw lastErr;
          return { data: true, time: new Date(slots[slots.length - 1] ?? latestCloud) };
        }, now);
        if (!cloudsOk) log(`radar: clouds failed: ${cloudsCache.error}`);
        if (latestCloud !== null) {
          // free the masks not in use: neither a wanted slot nor the mask a held frame is packed with
          const keep = new Set(times.map((t) => cloudSlotFor(t, latestCloud!)));
          const packed = new Set(times.map((t) => usedMask.get(t.getTime())).filter((m) => m != null));
          for (const [s, m] of [...cloudMasks]) if (!keep.has(s) && !packed.has(m)) cloudMasks.delete(s);
        }
      }

      // 3. the frames' layers, repacked where their cloud mask changed
      let dirty = fresh.length > 0 || windFor(grid).key !== composedWindKey || still === undefined;
      const raws: RawFrame[] = [];
      for (const f of history.frames()) {
        const c = cloudsFor(f.time, grid, gridTime);
        if (usedMask.get(f.time.getTime()) !== c.mask) {
          raws.push({ time: f.time, layers: packLayers(unpackLayers(f.layers).classes, c.mask, N), cloudTime: c.time });
          usedMask.set(f.time.getTime(), c.mask);
          dirty = true;
        } else {
          raws.push({ time: f.time, layers: f.layers, cloudTime: f.cloudTime });
        }
      }
      for (const f of fresh) {
        const c = cloudsFor(f.time, grid, gridTime);
        raws.push({ time: f.time, layers: packLayers(f.classes, c.mask, N), cloudTime: c.time });
        usedMask.set(f.time.getTime(), c.mask);
      }

      // 4. compose all frames when anything changed, 5. publish
      if (dirty && raws.length > 0) {
        await rebuild(raws, grid, gridTime);
        const held = new Set(history.frames().map((f) => f.time.getTime()));
        for (const t of [...usedMask.keys()]) if (!held.has(t)) usedMask.delete(t);
      }
      publish(status(false));
    } catch (err) {
      log(`radar: build failed: ${errText(err)}`);
      // the ring was not swapped: repack and compose everything at the next poll
      usedMask.clear();
      composedWindKey = -1;
      try {
        publish(status(true));
      } catch (err2) {
        log(`radar: ${errText(err2)}`);
      }
    } finally {
      busy = false;
    }
  };

  const timer = setInterval(() => void poll(), cfg.radarPollSec * 1000);
  timer.unref();
  const ready = poll();

  return { stop: () => clearInterval(timer), image, replay, ready, poll };
}
