// Precipitation type (pure): a pluggable step that refines the radar classes
// (0 none, 1 rain, 2 heavy rain, 3 snow, see mapcompose.ts) before a radar
// frame is painted. There is no free composite source for precipitation
// type, so sources are chained: the default is RainViewer's own snow colours,
// then the Open-Meteo grid fallback. A new source (for example a national
// hydrometeor classification) is one more object in the chain.

import { snowFallback } from "./mapcompose.js";
import type { MercBox } from "./mapgeo.js";
import type { GridData } from "./mapsources.js";

export interface PrecipContext {
  /** Time of the radar frame. */
  time: Date;
  /** The current grid, or null when there is none. */
  grid: GridData | null;
  /** The fitted box of the map area and its size in px. */
  fitted: MercBox;
  w: number;
  h: number;
}

export interface PrecipTypeSource {
  name: string;
  /** Returns the refined classes. Never modifies `classes` (it may return it unchanged). */
  refine(classes: Uint8Array, ctx: PrecipContext): Uint8Array;
}

/** The classes as `classifyRadar` gave them from the snow pink of tile option `_1` (`isSnowPink`): identity. */
export const radarSnowColours: PrecipTypeSource = {
  name: "radar-snow-colours",
  refine: (classes) => classes,
};

/** The grid snow fallback (`snowFallback`) on a copy; identity without a grid. */
export const gridSnowFallback: PrecipTypeSource = {
  name: "grid-snow-fallback",
  refine(classes, ctx) {
    if (!ctx.grid) return classes;
    const out = Uint8Array.from(classes);
    snowFallback(out, ctx.grid, ctx.fitted, ctx.w, ctx.h);
    return out;
  },
};

/** Runs the sources in order, each on the result of the previous one. */
export function chain(...sources: PrecipTypeSource[]): PrecipTypeSource {
  return {
    name: sources.map((s) => s.name).join("+"),
    refine: (classes, ctx) => sources.reduce((c, s) => s.refine(c, ctx), classes),
  };
}

/** The default precipitation-type step of the radar page. */
export const DEFAULT_PRECIP_TYPE: PrecipTypeSource = chain(radarSnowColours, gridSnowFallback);
