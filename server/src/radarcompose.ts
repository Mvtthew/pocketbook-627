// Radar compositor: one frame of the radar page (still or replay). Layers,
// bottom to top: clouds (the map page's gray); wind streamlines (current
// wind, assumption A of docs/radar-plan.md); a white edge of `PRECIP_HALO` px
// around every precipitation area; rain, heavy rain and snow with the map
// page's patterns (`precipGray`, anchored to the image so replay frames differ
// only where the precipitation does), so the wind stops at the white edge and
// does not show inside precipitation; then outline, cities, replay label/
// progress dots and the legend as one SVG (sharp). Pure apart from sharp and
// reading the outline asset.

import sharp from "sharp";
import { CITIES, type City } from "./cities.js";
import {
  FONT_FAMILY,
  gray,
  hhmm,
  LEVEL,
  loadOutline,
  NONE,
  paintPrecipSwatches,
  precipGray,
  quantizeAndHash,
  SWATCH,
  svgText,
} from "./mapcompose.js";
import { type MercBox, toPx } from "./mapgeo.js";
import type { MapImage } from "./server.js";
import { windLegendSvg } from "./wind.js";

/** Height of the radar legend strip: 3 rows (precipitation, wind, times); the credits row adds `RADAR_CREDITS_HEIGHT`. */
export const RADAR_LEGEND_HEIGHT = 102;
export const RADAR_CREDITS_HEIGHT = 28;

/** The legend strip height with or without the credits row (`RADAR_CREDITS`). */
export function radarLegendHeight(credits = false): number {
  return RADAR_LEGEND_HEIGHT + (credits ? RADAR_CREDITS_HEIGHT : 0);
}

/** Replay label box (top right of the map area) and progress dots (bottom of the map area). */
export const REPLAY_LABEL = { w: 118, h: 74, margin: 10, timeSize: 30, offsetSize: 20 } as const;
export const REPLAY_DOTS = { r: 6, step: 22, bottom: 10, pad: 8 } as const;

/** Width in px of the white edge drawn around precipitation areas (over clouds and wind). */
export const PRECIP_HALO = 3;

/**
 * The white edge around the precipitation of `classes` (`w` × `h`, NONE = no
 * precipitation): 1 for every pixel without precipitation within about `r` px
 * of one with it, else 0. A 3-4 chamfer distance in two passes (O(n), nearly
 * round); deterministic.
 */
export function precipHalo(classes: Uint8Array, w: number, h: number, r = PRECIP_HALO): Uint8Array {
  const n = w * h;
  const out = new Uint8Array(n);
  if (r <= 0 || !classes.some((c) => c !== NONE)) return out;
  const INF = 60000; // + 4 still fits a Uint16
  const d = new Uint16Array(n);
  for (let i = 0; i < n; i++) d[i] = classes[i] !== NONE ? 0 : INF;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = y * w + x;
      let v = d[i]!;
      if (v === 0) continue;
      if (x > 0) v = Math.min(v, d[i - 1]! + 3);
      if (y > 0) {
        v = Math.min(v, d[i - w]! + 3);
        if (x > 0) v = Math.min(v, d[i - w - 1]! + 4);
        if (x < w - 1) v = Math.min(v, d[i - w + 1]! + 4);
      }
      d[i] = v;
    }
  }
  const lim = 3 * r + 1;
  for (let y = h - 1; y >= 0; y--) {
    for (let x = w - 1; x >= 0; x--) {
      const i = y * w + x;
      let v = d[i]!;
      if (v === 0) continue;
      if (x < w - 1) v = Math.min(v, d[i + 1]! + 3);
      if (y < h - 1) {
        v = Math.min(v, d[i + w]! + 3);
        if (x < w - 1) v = Math.min(v, d[i + w + 1]! + 4);
        if (x > 0) v = Math.min(v, d[i + w - 1]! + 4);
      }
      d[i] = v;
      if (v <= lim) out[i] = 1;
    }
  }
  return out;
}

/** Legend rows, relative to the top of the legend strip. */
const ROW = { wind: 40, times: 90, credits: 118 } as const;

export interface RadarComposeInput {
  /** Whole image size (map area + legend strip). */
  width: number;
  height: number;
  /** `fitBbox(bbox, width, height - radarLegendHeight(credits))`. */
  fitted: MercBox;
  /** Precipitation classes (0 none, 1 rain, 2 heavy, 3 snow) of the map area, already refined (precip.ts), or null. */
  classes: Uint8Array | null;
  /** Cloud mask (1 = cloud) of the map area, or null. */
  clouds: Uint8Array | null;
  /** `windSvg(...)` in map-area pixels; "" for none. */
  windSvg: string;
  /** `windSummary(...)`, e.g. "max 40 km/h from W"; "" for none. */
  windSummary: string;
  /** Data time of each layer; null prints "n/a". */
  times: { radar: Date | null; clouds: Date | null; wind: Date | null };
  /** For the HH:MM times. Default "Europe/Warsaw". */
  timeZone?: string;
  /** Credits EUMETSAT only for "eumetsat". Default "eumetsat". */
  cloudSource?: "eumetsat" | "grid" | "off";
  /** Set for a replay frame: frame `index` (0 = oldest) of `count`; `newest` is the newest frame's time. */
  replay?: { index: number; count: number; newest: Date };
  /** Length of the replay in minutes, for the still's hint ("Tap: last 2 h"). Default 120. */
  historyMin?: number;
  /** Whether a replay exists (2 frames or more): only then does the still show the "Tap" hint. Default false. */
  hasReplay?: boolean;
  /** Whether the legend has the credits row (taller legend, shorter map area). Default false. */
  credits?: boolean;
  cities?: readonly City[];
  /** Outline rings of `[lon, lat]`; default: assets/podkarpackie.geojson. */
  outline?: readonly (readonly [number, number])[][];
}

export interface Rect {
  x: number;
  y: number;
  w: number;
  h: number;
}

/** Where the replay-only and still-only parts are drawn, for a `w` × `h` image (tests, partial updates). */
export function radarRegions(w: number, h: number, count: number, credits = false): { label: Rect; dots: Rect; hint: Rect } {
  const mh = Math.max(1, h - radarLegendHeight(credits));
  const L = REPLAY_LABEL;
  const D = REPLAY_DOTS;
  const dotsW = Math.max(1, count) * D.step + 2 * D.pad - (D.step - 2 * D.r);
  const dotsH = 2 * D.r + 2 * D.pad;
  return {
    label: { x: w - L.margin - L.w, y: L.margin, w: L.w, h: L.h },
    dots: { x: Math.round((w - dotsW) / 2), y: mh - D.bottom - dotsH, w: Math.round(dotsW), h: dotsH },
    hint: { x: Math.round(w * 0.6), y: mh + ROW.times - 22, w: w - Math.round(w * 0.6), h: 30 },
  };
}

/** "-1:50" for 110 minutes before the newest frame, "now" for the newest. */
export function replayOffset(time: Date, newest: Date): string {
  const min = Math.round((newest.getTime() - time.getTime()) / 60000);
  if (min <= 0) return "now";
  return `-${Math.floor(min / 60)}:${String(min % 60).padStart(2, "0")}`;
}

/** "Tap: last 2 h" / "Tap: last 90 min". */
export function replayHint(historyMin: number): string {
  return historyMin % 60 === 0 ? `Tap: last ${historyMin / 60} h` : `Tap: last ${historyMin} min`;
}

/**
 * Paints one radar frame, quantised to the 16 grays and hashed. Without
 * `replay` it is the still image (with the "Tap" hint when `hasReplay`); with it, a replay
 * frame with its time label and progress dots (no hint).
 */
export async function composeRadar(input: RadarComposeInput): Promise<MapImage> {
  const { width: w, height: h, fitted } = input;
  const credits = input.credits ?? false;
  const mh = Math.max(1, h - radarLegendHeight(credits));
  const n = w * mh;
  const tz = input.timeZone ?? "Europe/Warsaw";
  for (const [name, layer] of [["classes", input.classes], ["clouds", input.clouds]] as const) {
    if (layer && layer.length !== n) throw new Error(`${name} layer has ${layer.length} pixels, expected ${n}`);
  }
  const base = Buffer.alloc(w * h, 255);
  const cls = input.classes;
  const clouds = input.clouds;
  for (let y = 0; y < mh; y++) {
    for (let x = 0; x < w; x++) {
      const i = y * w + x;
      base[i] = precipGray(NONE, !!clouds?.[i], x, y);
    }
  }

  // Legend swatches straight into the buffer (exact grays and patterns), as on the map page.
  const y0 = mh;
  const step = (w - 24) / 4;
  const swatches = paintPrecipSwatches(base, w, h, y0);

  // Wind over the clouds, clipped to the map area (its own pass, so the precipitation can cover it).
  let buf = base;
  if (input.windSvg) {
    const windLayer = Buffer.from(
      `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}">` +
        `<clipPath id="maparea"><rect x="0" y="0" width="${w}" height="${mh}"/></clipPath>` +
        `<g clip-path="url(#maparea)">${input.windSvg}</g></svg>`,
    );
    const { data, info } = await sharp(base, { raw: { width: w, height: h, channels: 1 } })
      .composite([{ input: windLayer, left: 0, top: 0 }])
      .grayscale()
      .raw()
      .toBuffer({ resolveWithObject: true });
    buf = Buffer.alloc(w * h);
    for (let i = 0; i < buf.length; i++) buf[i] = data[i * info.channels]!;
  }

  // White edge, then the precipitation patterns, over clouds and wind.
  if (cls) {
    const halo = precipHalo(cls, w, mh);
    for (let y = 0; y < mh; y++) {
      for (let x = 0; x < w; x++) {
        const i = y * w + x;
        if (cls[i] !== NONE) buf[i] = precipGray(cls[i]!, !!clouds?.[i], x, y);
        else if (halo[i]) buf[i] = gray(LEVEL.clear);
      }
    }
  }

  const parts: string[] = [];
  // Map area: outline and labels, clipped to the map area.
  parts.push(`<clipPath id="maparea"><rect x="0" y="0" width="${w}" height="${mh}"/></clipPath>`);
  const rings = input.outline ?? loadOutline();
  const d = rings
    .map((ring) => ring.map(([lon, lat], k) => {
      const [x, y] = toPx(lon, lat, fitted, w, mh);
      return `${k ? "L" : "M"}${x.toFixed(1)},${y.toFixed(1)}`;
    }).join("") + "Z")
    .join("");
  parts.push(`<path d="${d}" fill="none" stroke="#000" stroke-width="3" stroke-linejoin="round" clip-path="url(#maparea)"/>`);
  for (const c of input.cities ?? CITIES) {
    const [x, y] = toPx(c.lon, c.lat, fitted, w, mh);
    if (x < 0 || y < 0 || x >= w || y >= mh) continue;
    parts.push(`<circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="6" fill="#000" stroke="#fff" stroke-width="4" paint-order="stroke"/>`);
    const left = c.label === "left";
    parts.push(svgText(left ? x - 11 : x + 11, y + 7, 20, c.name, { anchor: left ? "end" : undefined, bold: true, halo: true }));
  }

  // Replay: time label (top right) and progress dots (bottom of the map area).
  const rp = input.replay;
  if (rp) {
    const count = Math.max(1, rp.count);
    const reg = radarRegions(w, h, count, credits);
    const L = reg.label;
    const frameTime = input.times.radar ?? rp.newest;
    parts.push(`<rect x="${L.x + 1}" y="${L.y + 1}" width="${L.w - 2}" height="${L.h - 2}" fill="#fff" stroke="#000" stroke-width="2"/>`);
    parts.push(svgText(L.x + L.w / 2, L.y + 34, REPLAY_LABEL.timeSize, hhmm(frameTime, tz), { anchor: "middle", bold: true }));
    parts.push(svgText(L.x + L.w / 2, L.y + 62, REPLAY_LABEL.offsetSize, replayOffset(frameTime, rp.newest), { anchor: "middle" }));
    const D = reg.dots;
    const R = REPLAY_DOTS;
    parts.push(`<rect x="${D.x + 1}" y="${D.y + 1}" width="${D.w - 2}" height="${D.h - 2}" rx="${D.h / 2 - 1}" fill="#fff" stroke="#000" stroke-width="1.5"/>`);
    for (let k = 0; k < count; k++) {
      const cx = D.x + R.pad + R.r + k * R.step;
      const cy = D.y + D.h / 2;
      const cur = k === rp.index;
      parts.push(`<circle cx="${cx}" cy="${cy}" r="${cur ? R.r : R.r - 1}" fill="${cur ? "#000" : "#fff"}" stroke="#000" stroke-width="2"/>`);
    }
  }

  // Legend strip.
  parts.push(`<rect x="0" y="${y0}" width="${w}" height="2" fill="#000"/>`);
  swatches.forEach((s, k) => parts.push(svgText(12 + k * step + SWATCH.w + 8, y0 + 29, 20, s.label)));
  parts.push(windLegendSvg(12, y0 + ROW.wind));
  if (input.windSummary) parts.push(svgText(w - 12, y0 + ROW.wind + 18, 18, input.windSummary, { anchor: "end" }));
  const t = input.times;
  parts.push(svgText(12, y0 + ROW.times, 20, `Radar ${hhmm(t.radar, tz)} · Clouds ${hhmm(t.clouds, tz)} · Wind ${hhmm(t.wind, tz)}`));
  if (!rp && input.hasReplay) parts.push(svgText(w - 12, y0 + ROW.times, 20, replayHint(input.historyMin ?? 120), { anchor: "end", bold: true }));
  if (credits) {
    const cloudSource = input.cloudSource ?? "eumetsat";
    const year = (t.clouds ?? t.radar ?? t.wind ?? new Date()).getUTCFullYear();
    const credit = ["RainViewer", cloudSource === "eumetsat" ? `© EUMETSAT ${year}` : null, "Open-Meteo.com", "GUGiK/polska-geojson"]
      .filter((x) => x !== null)
      .join(" · ");
    parts.push(svgText(12, y0 + ROW.credits, 18, credit));
  }

  const svg = Buffer.from(
    `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}" font-family="${FONT_FAMILY}">${parts.join("")}</svg>`,
  );
  const { data, info } = await sharp(buf, { raw: { width: w, height: h, channels: 1 } })
    .composite([{ input: svg, left: 0, top: 0 }])
    .grayscale()
    .raw()
    .toBuffer({ resolveWithObject: true });
  const { pixels, hash } = quantizeAndHash(data, info.channels, w, h);
  return { pixels, width: w, height: h, hash };
}
