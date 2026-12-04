// Wind field and streamlines (pure): u/v from the Open-Meteo grid, Catmull-Rom
// interpolation, Jobard–Lefer evenly spaced streamlines, and the SVG of tapered
// "comet" segments with arrowheads plus its legend. Deterministic: the same grid
// gives the same lines, the same SVG and so the same pixels.

import { type MercBox, pxToLonLat } from "./mapgeo.js";

/** The one place to change the display unit. Data stays m/s; convert only for display and classes. */
export const WIND_UNIT = { label: "km/h", perMs: 3.6 } as const;

/** Speed classes: `min` in the display unit (ascending), full width in px at the head, gray level 0–15. */
export const WIND_CLASSES: readonly { min: number; width: number; level: number }[] = [
  { min: 0, width: 1.4, level: 6 },
  { min: 10, width: 2.2, level: 0 },
  { min: 25, width: 3.4, level: 0 },
  { min: 45, width: 5, level: 0 },
];

/** Streamline and comet tuning (px; `vMin` in m/s). `dSep` is the main knob. */
export const WIND = { dSep: 36, dTestRatio: 0.5, step: 2, vMin: 0.5, maxLen: 900, minLen: 40, cometLen: 150, casing: 1.5 } as const;

/** Comet drawing details that are not in `WIND`. */
const COMET = {
  gap: 8, // px of arc between comets of one line
  tail: 0.2, // tail half-width as a fraction of the head half-width
  headLen: 3.2, // arrowhead length / W
  headHalf: 1.9, // arrowhead half-width / W
  minHeadLen: 7, // px: keeps the light-wind arrowheads visible
  minHeadHalf: 3, // px
  vertexEvery: 2, // use every n-th sample (of `step` px) as a polygon vertex
} as const;

/** Legend layout: one row, `height` px tall, labels at the map legend's font size. */
export const WIND_LEGEND = { sample: 44, gap: 6, spacing: 18, fontSize: 20, height: 24 } as const;

/** The minimal grid input; `GridData` from mapsources satisfies it. Row-major, south to north, west to east. */
export interface WindGrid {
  cols: number;
  rows: number;
  cells: readonly { lon: number; lat: number; windSpeed: number; windDir: number }[];
}

/** Screen direction (y grows down), magnitude in m/s; null outside the area. */
export interface WindField {
  at(x: number, y: number): [vx: number, vy: number] | null;
}

export interface Streamline {
  /** x,y pairs in downstream order. */
  pts: Float32Array;
  /** m/s per point. */
  speeds: Float32Array;
}

// ---------------------------------------------------------------- field

/** Meteorological "from" direction (deg) and speed → east/north components `[u, v]`. */
export function windUV(speed: number, fromDeg: number): [u: number, v: number] {
  if (!Number.isFinite(speed) || !Number.isFinite(fromDeg)) return [0, 0];
  const t = (fromDeg * Math.PI) / 180;
  return [-speed * Math.sin(t), -speed * Math.cos(t)];
}

function catmullRom(p0: number, p1: number, p2: number, p3: number, t: number): number {
  return 0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
}

/** Bicubic Catmull-Rom of u and v at lon/lat, in grid-index space with clamped indices. */
export function gridInterpolator(grid: WindGrid): (lon: number, lat: number) => [u: number, v: number] {
  const { cols, rows, cells } = grid;
  if (cols < 1 || rows < 1 || cells.length < cols * rows) return () => [0, 0];
  const u = new Float64Array(cols * rows);
  const v = new Float64Array(cols * rows);
  for (let k = 0; k < cols * rows; k++) [u[k], v[k]] = windUV(cells[k].windSpeed, cells[k].windDir);
  const lon0 = cells[0].lon;
  const lat0 = cells[0].lat;
  const dLon = cols > 1 ? (cells[cols - 1].lon - lon0) / (cols - 1) : 1;
  const dLat = rows > 1 ? (cells[(rows - 1) * cols].lat - lat0) / (rows - 1) : 1;
  const clampI = (i: number, n: number) => (i < 0 ? 0 : i > n - 1 ? n - 1 : i);
  const sample = (a: Float64Array, fi: number, fj: number): number => {
    const i1 = Math.floor(fi);
    const j1 = Math.floor(fj);
    const tx = fi - i1;
    const ty = fj - j1;
    const row = (j: number) => {
      const r = clampI(j, rows) * cols;
      return catmullRom(
        a[r + clampI(i1 - 1, cols)],
        a[r + clampI(i1, cols)],
        a[r + clampI(i1 + 1, cols)],
        a[r + clampI(i1 + 2, cols)],
        tx,
      );
    };
    return catmullRom(row(j1 - 1), row(j1), row(j1 + 1), row(j1 + 2), ty);
  };
  return (lon, lat) => {
    let fi = cols > 1 && dLon !== 0 ? (lon - lon0) / dLon : 0;
    let fj = rows > 1 && dLat !== 0 ? (lat - lat0) / dLat : 0;
    // gridPoints rounds positions to 1e-4 deg: snap near-integer indices so nodes give node values.
    if (Math.abs(fi - Math.round(fi)) < 1e-3) fi = Math.round(fi);
    if (Math.abs(fj - Math.round(fj)) < 1e-3) fj = Math.round(fj);
    // Constant extrapolation past the grid edges.
    fi = Math.min(cols - 1, Math.max(0, fi));
    fj = Math.min(rows - 1, Math.max(0, fj));
    return [sample(u, fi, fj), sample(v, fi, fj)];
  };
}

const LATTICE = 8;

/**
 * The wind over a `w` × `h` px map area showing `fitted`. The grid is interpolated on a
 * lattice every 8 px, and `at()` interpolates bilinearly on that lattice.
 */
export function windField(grid: WindGrid, fitted: MercBox, w: number, h: number): WindField {
  const interp = gridInterpolator(grid);
  const nx = Math.ceil(w / LATTICE) + 1;
  const ny = Math.ceil(h / LATTICE) + 1;
  const vx = new Float64Array(nx * ny);
  const vy = new Float64Array(nx * ny);
  for (let j = 0; j < ny; j++) {
    for (let i = 0; i < nx; i++) {
      // pxToLonLat takes a pixel index and adds 0.5; lattice nodes are continuous positions.
      const [lon, lat] = pxToLonLat(i * LATTICE - 0.5, j * LATTICE - 0.5, fitted, w, h);
      const [u, v] = interp(lon, lat);
      vx[j * nx + i] = u;
      vy[j * nx + i] = -v; // Mercator is conformal; y grows down
    }
  }
  return {
    at(x, y) {
      if (!(x >= 0 && y >= 0 && x < w && y < h)) return null;
      const gx = x / LATTICE;
      const gy = y / LATTICE;
      const i = Math.min(nx - 2, Math.floor(gx));
      const j = Math.min(ny - 2, Math.floor(gy));
      const tx = gx - i;
      const ty = gy - j;
      const k = j * nx + i;
      const bl = (a: Float64Array) =>
        (a[k] * (1 - tx) + a[k + 1] * tx) * (1 - ty) + (a[k + nx] * (1 - tx) + a[k + nx + 1] * tx) * ty;
      return [bl(vx), bl(vy)];
    },
  };
}

// ---------------------------------------------------------------- streamlines

/** Points binned in square cells; `near` checks the 3×3 neighbourhood (radius ≤ cell size). */
class PointHash {
  private readonly cells: number[][];
  private readonly nx: number;
  private readonly ny: number;
  constructor(
    w: number,
    h: number,
    private readonly size: number,
  ) {
    this.nx = Math.max(1, Math.ceil(w / size));
    this.ny = Math.max(1, Math.ceil(h / size));
    this.cells = Array.from({ length: this.nx * this.ny }, () => []);
  }
  private cell(x: number, y: number): number {
    const i = Math.min(this.nx - 1, Math.max(0, Math.floor(x / this.size)));
    const j = Math.min(this.ny - 1, Math.max(0, Math.floor(y / this.size)));
    return j * this.nx + i;
  }
  add(x: number, y: number, tag = 0): void {
    this.cells[this.cell(x, y)].push(x, y, tag);
  }
  /** True when a point closer than `r` exists whose tag passes `skip` (if given, skipped when it returns true). */
  near(x: number, y: number, r: number, skip?: (tag: number) => boolean): boolean {
    const r2 = r * r;
    const ci = Math.min(this.nx - 1, Math.max(0, Math.floor(x / this.size)));
    const cj = Math.min(this.ny - 1, Math.max(0, Math.floor(y / this.size)));
    for (let j = Math.max(0, cj - 1); j <= Math.min(this.ny - 1, cj + 1); j++) {
      for (let i = Math.max(0, ci - 1); i <= Math.min(this.nx - 1, ci + 1); i++) {
        const c = this.cells[j * this.nx + i];
        for (let k = 0; k < c.length; k += 3) {
          const dx = c[k] - x;
          const dy = c[k + 1] - y;
          if (dx * dx + dy * dy < r2 && !(skip && skip(c[k + 2]))) return true;
        }
      }
    }
    return false;
  }
}

/**
 * Evenly spaced streamlines (Jobard & Lefer 1997) over a `w` × `h` area: RK2 on the unit
 * direction with step `step` px, seeds at ±`dSep` from accepted lines, then a lattice of
 * seeds every `dSep` for regions cut off by calm air. Deterministic.
 */
export function streamlines(field: WindField, w: number, h: number, opts?: Partial<typeof WIND>): Streamline[] {
  const o = { ...WIND, ...opts };
  const { dSep, step, vMin, maxLen, minLen } = o;
  const dTest = dSep * o.dTestRatio;
  const selfSkipArc = 2 * dSep; // own samples closer in arc than this are ignored
  const all = new PointHash(w, h, dSep);
  const lines: Streamline[] = [];
  const queue: Streamline[] = [];

  const speedAt = (x: number, y: number): number => {
    const v = field.at(x, y);
    return v ? Math.hypot(v[0], v[1]) : -1;
  };
  const dirAt = (x: number, y: number, sign: number): [number, number] | null => {
    const v = field.at(x, y);
    if (!v) return null;
    const s = Math.hypot(v[0], v[1]);
    if (!(s >= vMin)) return null;
    return [(sign * v[0]) / s, (sign * v[1]) / s];
  };

  const trace = (sx: number, sy: number): Streamline | null => {
    const own = new PointHash(w, h, dSep);
    const s0 = speedAt(sx, sy);
    own.add(sx, sy, 0);
    const halves: { xs: number[]; ys: number[]; sp: number[] }[] = [];
    let used = 0;
    for (const sign of [-1, 1]) {
      const xs: number[] = [];
      const ys: number[] = [];
      const sp: number[] = [];
      const budget = sign < 0 ? maxLen / 2 : maxLen - used;
      let x = sx;
      let y = sy;
      let arc = 0;
      while (arc + step <= budget + 1e-9) {
        const k1 = dirAt(x, y, sign);
        if (!k1) break;
        const k2 = dirAt(x + (k1[0] * step) / 2, y + (k1[1] * step) / 2, sign);
        if (!k2) break;
        const nx = x + k2[0] * step;
        const ny = y + k2[1] * step;
        const s = speedAt(nx, ny);
        if (!(s >= vMin)) break;
        if (all.near(nx, ny, dTest)) break;
        const a = sign * (arc + step);
        if (own.near(nx, ny, dTest, (tag) => Math.abs(tag - a) <= selfSkipArc)) break;
        own.add(nx, ny, a);
        xs.push(nx);
        ys.push(ny);
        sp.push(s);
        x = nx;
        y = ny;
        arc += step;
      }
      used += arc;
      halves.push({ xs, ys, sp });
    }
    if (used < minLen) return null;
    const [back, fwd] = halves;
    const n = back.xs.length + 1 + fwd.xs.length;
    const pts = new Float32Array(2 * n);
    const speeds = new Float32Array(n);
    let k = 0;
    for (let i = back.xs.length - 1; i >= 0; i--, k++) {
      pts[2 * k] = back.xs[i];
      pts[2 * k + 1] = back.ys[i];
      speeds[k] = back.sp[i];
    }
    pts[2 * k] = sx;
    pts[2 * k + 1] = sy;
    speeds[k++] = s0;
    for (let i = 0; i < fwd.xs.length; i++, k++) {
      pts[2 * k] = fwd.xs[i];
      pts[2 * k + 1] = fwd.ys[i];
      speeds[k] = fwd.sp[i];
    }
    return { pts, speeds };
  };

  // A small tolerance so seeds placed exactly dSep off a slightly curved line still pass.
  const seedClear = dSep - step / 2;
  const trySeed = (x: number, y: number): boolean => {
    if (!(x >= 0 && y >= 0 && x < w && y < h)) return false;
    if (!(speedAt(x, y) >= vMin)) return false;
    if (all.near(x, y, seedClear)) return false;
    const line = trace(x, y);
    if (!line) return false;
    for (let i = 0; i < line.pts.length; i += 2) all.add(line.pts[i], line.pts[i + 1]);
    lines.push(line);
    queue.push(line);
    return true;
  };

  const drain = () => {
    while (queue.length) {
      const line = queue.shift()!;
      const n = line.pts.length / 2;
      const every = Math.max(1, Math.round(dSep / 2 / step));
      for (let i = 0; i < n; i += every) {
        const a = Math.max(0, i - 1);
        const b = Math.min(n - 1, i + 1);
        let tx = line.pts[2 * b] - line.pts[2 * a];
        let ty = line.pts[2 * b + 1] - line.pts[2 * a + 1];
        const len = Math.hypot(tx, ty);
        if (len === 0) continue;
        tx /= len;
        ty /= len;
        const x = line.pts[2 * i];
        const y = line.pts[2 * i + 1];
        for (const side of [1, -1]) trySeed(x - side * ty * dSep, y + side * tx * dSep);
      }
    }
  };

  trySeed(w / 2, h / 2);
  drain();
  for (let y = dSep / 2; y < h; y += dSep) {
    for (let x = dSep / 2; x < w; x += dSep) {
      if (trySeed(x, y)) drain();
    }
  }
  return lines;
}

// ---------------------------------------------------------------- comets

export type WindClass = (typeof WIND_CLASSES)[number];

/** The class of a speed in m/s (converted with `unit`). */
export function windClass(
  speedMs: number,
  classes: readonly WindClass[] = WIND_CLASSES,
  unit: { perMs: number } = WIND_UNIT,
): WindClass {
  const d = speedMs * unit.perMs;
  let c = classes[0];
  for (const k of classes) if (d >= k.min) c = k;
  return c;
}

/** One comet: a tapered body along `pts` with half-widths `hw`, then an arrowhead to `tip`. */
export interface Comet {
  cls: WindClass;
  /** Body centreline x,y pairs, tail first, ending at the head base. */
  pts: number[];
  /** Half-width at each body point; grows from tail to head. */
  hw: number[];
  /** Arrowhead base half-width and tip point. */
  headHalf: number;
  tip: [number, number];
}

/** A comet along a centreline (x,y pairs, downstream order), ending in an arrowhead at its last point. */
function cometAlong(xs: number[], ys: number[], cls: WindClass): Comet | null {
  const n = xs.length;
  if (n < 2) return null;
  const arc = [0];
  for (let i = 1; i < n; i++) arc.push(arc[i - 1] + Math.hypot(xs[i] - xs[i - 1], ys[i] - ys[i - 1]));
  const L = arc[n - 1];
  if (L <= 0) return null;
  const W = cls.width / 2;
  // The head takes at most 40% of a short comet.
  let headLen = Math.max(COMET.headLen * W, COMET.minHeadLen);
  let headHalf = Math.max(COMET.headHalf * W, COMET.minHeadHalf);
  if (headLen > 0.4 * L) {
    const f = (0.4 * L) / headLen;
    headLen *= f;
    headHalf *= Math.max(0.5, f);
  }
  const bodyLen = L - headLen;
  const pts: number[] = [];
  const hw: number[] = [];
  const push = (x: number, y: number, s: number) => {
    pts.push(x, y);
    hw.push(W * (COMET.tail + (1 - COMET.tail) * Math.min(1, s / bodyLen)));
  };
  for (let i = 0; i < n; i++) {
    if (arc[i] >= bodyLen) {
      // The head base, interpolated on the segment that crosses it.
      const t = i > 0 ? (bodyLen - arc[i - 1]) / (arc[i] - arc[i - 1] || 1) : 0;
      const bx = i > 0 ? xs[i - 1] + (xs[i] - xs[i - 1]) * t : xs[0];
      const by = i > 0 ? ys[i - 1] + (ys[i] - ys[i - 1]) * t : ys[0];
      if (!pts.length || pts[pts.length - 2] !== bx || pts[pts.length - 1] !== by) push(bx, by, bodyLen);
      break;
    }
    if (i % COMET.vertexEvery === 0 || i === 0) push(xs[i], ys[i], arc[i]);
  }
  if (pts.length < 4) {
    // Too short for a body: a stub from the first point.
    pts.unshift(xs[0], ys[0]);
    hw.unshift(W * COMET.tail);
  }
  return { cls, pts, hw, headHalf, tip: [xs[n - 1], ys[n - 1]] };
}

/** Cuts streamlines into comets of about `cometLen` px of arc with small gaps. */
export function comets(lines: readonly Streamline[], opts?: Partial<typeof WIND>): Comet[] {
  const cometLen = opts?.cometLen ?? WIND.cometLen;
  const out: Comet[] = [];
  lines.forEach((line, li) => {
    const n = line.pts.length / 2;
    if (n < 2) return;
    const arc = new Float64Array(n);
    for (let i = 1; i < n; i++) {
      arc[i] = arc[i - 1] + Math.hypot(line.pts[2 * i] - line.pts[2 * i - 2], line.pts[2 * i + 1] - line.pts[2 * i - 1]);
    }
    const L = arc[n - 1];
    // Pieces of `cometLen`, with a per-line phase (golden ratio on the line index) so heads of
    // neighbouring lines do not line up in columns. Pieces shorter than `minPiece` are merged.
    const period = cometLen + COMET.gap;
    const minPiece = 0.4 * cometLen;
    const phase = ((li * 0.6180339887) % 1) * period;
    const spans: [number, number][] = [];
    let start = 0;
    for (let cut = phase; cut < L; cut += period) {
      if (cut - COMET.gap - start < minPiece) continue; // first piece too short: merge into the next
      if (L - cut < minPiece) break; // last piece too short: the current one runs to the end
      spans.push([start, cut - COMET.gap]);
      start = cut;
    }
    spans.push([start, L]);
    let i = 0;
    for (const [a, b] of spans) {
      while (i < n - 1 && arc[i] < a) i++;
      const xs: number[] = [];
      const ys: number[] = [];
      let sum = 0;
      let j = i;
      for (; j < n && arc[j] <= b + 1e-6; j++) {
        xs.push(line.pts[2 * j]);
        ys.push(line.pts[2 * j + 1]);
        sum += line.speeds[j];
      }
      if (xs.length < 2) continue;
      const c = cometAlong(xs, ys, windClass(sum / xs.length));
      if (c) out.push(c);
      i = j;
    }
  });
  return out;
}

const f1 = (v: number) => (Math.round(v * 10) / 10).toString();
const grayHex = (level: number) => {
  const h = Math.max(0, Math.min(15, Math.round(level))).toString(16);
  return `#${h}${h}${h}${h}${h}${h}`;
};

/** The outline path of a comet: left side tail→head, the arrowhead, right side back. */
export function cometPath(c: Comet): string {
  const n = c.pts.length / 2;
  const left: string[] = [];
  const right: string[] = [];
  const normal = (i: number): [number, number] => {
    const a = Math.max(0, i - 1);
    const b = Math.min(n - 1, i + 1);
    let tx = c.pts[2 * b] - c.pts[2 * a];
    let ty = c.pts[2 * b + 1] - c.pts[2 * a + 1];
    if (b === n - 1 && i === n - 1) {
      // At the head base, follow the direction to the tip.
      tx = c.tip[0] - c.pts[2 * a];
      ty = c.tip[1] - c.pts[2 * a + 1];
    }
    const len = Math.hypot(tx, ty) || 1;
    return [-ty / len, tx / len];
  };
  let nb: [number, number] = [0, 1];
  for (let i = 0; i < n; i++) {
    const [nx, ny] = normal(i);
    nb = [nx, ny];
    const x = c.pts[2 * i];
    const y = c.pts[2 * i + 1];
    left.push(`${f1(x + nx * c.hw[i])} ${f1(y + ny * c.hw[i])}`);
    right.push(`${f1(x - nx * c.hw[i])} ${f1(y - ny * c.hw[i])}`);
  }
  const bx = c.pts[2 * n - 2];
  const by = c.pts[2 * n - 1];
  const head =
    `${f1(bx + nb[0] * c.headHalf)} ${f1(by + nb[1] * c.headHalf)}L${f1(c.tip[0])} ${f1(c.tip[1])}` +
    `L${f1(bx - nb[0] * c.headHalf)} ${f1(by - nb[1] * c.headHalf)}`;
  return `M${left.join("L")}L${head}L${right.reverse().join("L")}Z`;
}

function cometsSvg(cs: readonly Comet[]): string {
  // One path per class keeps the SVG small; each subpath is filled on its own (nonzero, no overlap).
  const byLevel = new Map<number, string[]>();
  for (const c of cs) {
    const k = c.cls.level;
    if (!byLevel.has(k)) byLevel.set(k, []);
    byLevel.get(k)!.push(cometPath(c));
  }
  const parts: string[] = [];
  // Casings of all comets first, so no casing covers a neighbour's fill.
  const allPaths = cs.map(cometPath).join("");
  if (allPaths) {
    parts.push(
      `<path d="${allPaths}" fill="#fff" stroke="#fff" stroke-width="${f1(2 * WIND.casing)}" stroke-linejoin="round"/>`,
    );
  }
  for (const [level, paths] of [...byLevel.entries()].sort((a, b) => b[0] - a[0])) {
    parts.push(`<path d="${paths.join("")}" fill="${grayHex(level)}"/>`);
  }
  return parts.join("");
}

/** A `<g>` of comet polygons with white casing, for composition over the map area. */
export function windSvg(lines: Streamline[]): string {
  return `<g class="wind">${cometsSvg(comets(lines))}</g>`;
}

// ---------------------------------------------------------------- legend and summary

/** Legend labels from `classes` and `unit`: "<10", "10-25", "25-45", ">45 km/h". */
export function windLegendLabels(
  classes: readonly WindClass[] = WIND_CLASSES,
  unit: { label: string } = WIND_UNIT,
): string[] {
  return classes.map((c, k) => {
    if (classes.length === 1) return unit.label;
    if (k === 0) return `<${classes[1].min}`;
    if (k === classes.length - 1) return `>${c.min} ${unit.label}`;
    return `${c.min}-${classes[k + 1].min}`;
  });
}

const labelWidth = (s: string) => s.length * WIND_LEGEND.fontSize * 0.6;

/** Approximate width of `windLegendSvg` in px (labels estimated at 0.6 em per character). */
export function windLegendWidth(): number {
  const L = WIND_LEGEND;
  const labels = windLegendLabels();
  return labels.reduce((s, t) => s + L.sample + L.gap + labelWidth(t), 0) + L.spacing * (labels.length - 1);
}

function escapeXml(s: string): string {
  return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
}

/**
 * One legend row with its top-left corner at (`x`, `y`), `WIND_LEGEND.height` px tall:
 * a sample comet (pointing right) and its label per class.
 */
export function windLegendSvg(x: number, y: number, fontFamily?: string): string {
  const L = WIND_LEGEND;
  const labels = windLegendLabels();
  const cy = y + L.height / 2;
  const cs: Comet[] = [];
  const texts: string[] = [];
  let cx = x;
  WIND_CLASSES.forEach((cls, k) => {
    const xs: number[] = [];
    const ys: number[] = [];
    for (let s = 0; s <= L.sample; s += WIND.step) {
      xs.push(cx + s);
      ys.push(cy);
    }
    const c = cometAlong(xs, ys, cls);
    if (c) cs.push(c);
    const tx = cx + L.sample + L.gap;
    texts.push(
      `<text x="${f1(tx)}" y="${f1(cy + L.fontSize * 0.36)}" font-size="${L.fontSize}" fill="#000">${escapeXml(labels[k])}</text>`,
    );
    cx = tx + labelWidth(labels[k]) + L.spacing;
  });
  const ff = fontFamily ? ` font-family="${escapeXml(fontFamily)}"` : "";
  return `<g class="wind-legend"${ff}>${cometsSvg(cs)}${texts.join("")}</g>`;
}

const COMPASS = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"] as const;

/** 8-point compass name of a "from" direction in degrees. */
export function compass(deg: number): string {
  const d = ((deg % 360) + 360) % 360;
  return COMPASS[Math.round(d / 45) % 8];
}

/** The strongest cell, e.g. "max 40 km/h from W"; "" for an empty grid. */
export function windSummary(grid: WindGrid): string {
  let best: WindGrid["cells"][number] | null = null;
  for (const c of grid.cells) {
    if (!Number.isFinite(c.windSpeed) || !Number.isFinite(c.windDir)) continue;
    if (!best || c.windSpeed > best.windSpeed) best = c;
  }
  if (!best) return "";
  return `max ${Math.round(best.windSpeed * WIND_UNIT.perMs)} ${WIND_UNIT.label} from ${compass(best.windDir)}`;
}
