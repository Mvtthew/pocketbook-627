// Radar history (pure, no clock): the bounded ring of recent radar frames,
// each with its layers and its composed replay frame packed as gray4, and the
// replay strip built from them (see `GET /api/radar/replay.gray` in
// docs/protocol.md).

import { createHash } from "node:crypto";
import { gzipSync } from "node:zlib";

export interface RadarFrame {
  /** Radar data time (from the RainViewer index). */
  time: Date;
  /** Per map-area pixel: precipitation class (0-3) | cloud << 2. */
  layers: Uint8Array;
  /** Time of the cloud slot used, or null when there were no clouds. */
  cloudTime: Date | null;
  /** The composed replay frame (whole image), gray4 packed (`packGray4`). */
  packed: Buffer;
  /** The 8-bit still image; kept on the newest frame only. */
  still?: Buffer;
}

export interface RadarStrip {
  /** The packed frames back to back, oldest first. */
  body: Buffer;
  /** `body` gzip-compressed (level 6). */
  gzip: Buffer;
  /** First 16 lowercase hex digits of the SHA-256 of `body`. */
  hash: string;
  /** Number of frames. */
  count: number;
}

export interface RadarHistoryOptions {
  /** Frames older than newest − windowMs are dropped. */
  windowMs: number;
  /** At most this many frames are kept (the oldest go first). */
  maxFrames: number;
}

/** The ring never holds more than this, whatever the options say (the device takes 24). */
export const RADAR_HISTORY_MAX_FRAMES = 16;

export class RadarHistory {
  private readonly windowMs: number;
  private readonly maxFrames: number;
  private list: RadarFrame[] = [];
  private stripCache: RadarStrip | undefined | null = null; // null: not built since the last change

  constructor(opts: RadarHistoryOptions) {
    if (!(opts.windowMs >= 0)) throw new Error("RadarHistory: windowMs must be >= 0");
    this.windowMs = opts.windowMs;
    this.maxFrames = Math.max(1, Math.min(RADAR_HISTORY_MAX_FRAMES, Math.floor(opts.maxFrames)));
  }

  has(time: Date): boolean {
    const t = time.getTime();
    return this.list.some((f) => f.time.getTime() === t);
  }

  /**
   * Adds a frame, keeping the ring sorted by time; a frame with the same
   * time replaces the old one. Then prunes frames older than
   * newest − window (relative to the newest frame, not to now, so an outage
   * of the source does not empty the ring) and the oldest beyond `maxFrames`.
   * Only the newest frame keeps its `still`. The frame is copied (shallow).
   */
  put(f: RadarFrame): void {
    const t = f.time.getTime();
    const next = this.list.filter((x) => x.time.getTime() !== t);
    next.push({ ...f });
    this.setList(next);
  }

  /** Replaces all frames (e.g. after recomposing them), with the same pruning as `put`. */
  replaceAll(frames: readonly RadarFrame[]): void {
    const byTime = new Map<number, RadarFrame>();
    for (const f of frames) byTime.set(f.time.getTime(), { ...f });
    this.setList([...byTime.values()]);
  }

  clear(): void {
    this.setList([]);
  }

  private setList(next: RadarFrame[]): void {
    next.sort((a, b) => a.time.getTime() - b.time.getTime());
    const newest = next[next.length - 1];
    if (newest) {
      const from = newest.time.getTime() - this.windowMs;
      next = next.filter((x) => x.time.getTime() >= from);
      if (next.length > this.maxFrames) next = next.slice(next.length - this.maxFrames);
      for (let i = 0; i < next.length - 1; i++) {
        if (next[i]!.still !== undefined) {
          const { still: _drop, ...rest } = next[i]!;
          next[i] = rest;
        }
      }
    }
    this.list = next;
    this.stripCache = null;
  }

  /** Oldest first. */
  frames(): readonly RadarFrame[] {
    return this.list;
  }

  newest(): RadarFrame | undefined {
    return this.list[this.list.length - 1];
  }

  /**
   * The replay strip of all frames, oldest first; undefined with fewer than
   * 2 frames. Built (and gzipped) once and cached until the next change.
   */
  strip(): RadarStrip | undefined {
    if (this.stripCache !== null) return this.stripCache;
    if (this.list.length < 2) {
      this.stripCache = undefined;
      return undefined;
    }
    const size = this.list[0]!.packed.length;
    if (this.list.some((f) => f.packed.length !== size)) throw new Error("RadarHistory: frames of different sizes");
    const body = Buffer.concat(this.list.map((f) => f.packed));
    this.stripCache = {
      body,
      gzip: gzipSync(body, { level: 6 }),
      hash: createHash("sha256").update(body).digest("hex").slice(0, 16),
      count: this.list.length,
    };
    return this.stripCache;
  }

  /** Bytes held: layers, packed frames, the still and the cached strip (body and gzip). */
  bytes(): number {
    let n = 0;
    for (const f of this.list) n += f.layers.byteLength + f.packed.length + (f.still?.length ?? 0);
    if (this.stripCache) n += this.stripCache.body.length + this.stripCache.gzip.length;
    return n;
  }
}

/**
 * 8-bit grays (multiples of 17; others are rounded to the nearest level) →
 * 4-bit levels, two pixels per byte, high nibble first. With an odd count
 * the low nibble of the last byte is 0.
 */
export function packGray4(px: Uint8Array): Buffer {
  const n = px.length;
  const out = Buffer.alloc(Math.ceil(n / 2));
  for (let i = 0; i < n; i += 2) {
    const hi = Math.round(px[i]! / 17);
    const lo = i + 1 < n ? Math.round(px[i + 1]! / 17) : 0;
    out[i >> 1] = (hi << 4) | lo;
  }
  return out;
}

/** The inverse of `packGray4` for `n` pixels: each nibble × 17. */
export function unpackGray4(b: Uint8Array, n: number): Buffer {
  if (b.length < Math.ceil(n / 2)) throw new Error(`unpackGray4: ${b.length} bytes hold fewer than ${n} pixels`);
  const out = Buffer.alloc(n);
  for (let i = 0; i < n; i++) {
    const v = b[i >> 1]!;
    out[i] = (i & 1 ? v & 15 : v >> 4) * 17;
  }
  return out;
}

/** Packs per-pixel precipitation classes (0-3) and a cloud mask into one layer array. */
export function packLayers(classes: Uint8Array | null, clouds: Uint8Array | null, n: number): Uint8Array {
  const out = new Uint8Array(n);
  for (let i = 0; i < n; i++) out[i] = ((classes?.[i] ?? 0) & 3) | ((clouds?.[i] ? 1 : 0) << 2);
  return out;
}

/** The inverse of `packLayers`. */
export function unpackLayers(layers: Uint8Array): { classes: Uint8Array; clouds: Uint8Array } {
  const classes = new Uint8Array(layers.length);
  const clouds = new Uint8Array(layers.length);
  for (let i = 0; i < layers.length; i++) {
    classes[i] = layers[i]! & 3;
    clouds[i] = (layers[i]! >> 2) & 1;
  }
  return { classes, clouds };
}
