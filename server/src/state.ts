import { EventEmitter } from "node:events";

export const STATUSES = ["ok", "warn", "error", "unknown"] as const;
export type Status = (typeof STATUSES)[number];

export const WIDGET_TYPES = ["tile", "line", "bar", "donut", "weather", "map"] as const;
export type WidgetType = (typeof WIDGET_TYPES)[number];

/** Types POST /api/tiles/:id may create; `weather` and `map` are written by the server only. */
export const POST_TYPES = ["tile", "line", "bar", "donut"] as const satisfies readonly WidgetType[];
export type PostType = (typeof POST_TYPES)[number];

/** Device limits (docs/protocol.md). The Store cuts data to these. */
export const LIMITS = {
  maxW: 4,
  maxH: 6,
  maxCols: 4,
  maxRows: 6,
  maxSeries: 3,
  maxLinePoints: 120,
  maxBars: 24,
  maxSegments: 6,
  maxShade: 15,
  maxPages: 8,
  maxWidgetsPerPage: 32,
  /** Largest state document the device accepts (NET_BODY_MAX in device/src/net.c). */
  maxStateBytes: 256 * 1024,
  maxFacts: 6,
  /** Weather points, labels and marks (first ones kept). */
  maxWeatherPoints: 24,
  /** Map image width and height. */
  maxImageSide: 1024,
  /** Map image width × height. */
  maxImageBytes: 786432,
  /** Page `refreshSec` range. */
  minRefreshSec: 10,
  maxRefreshSec: 86400,
} as const;

/** Widget types each type-specific patch field applies to; other fields apply to every type. */
export const FIELD_TYPES = {
  series: ["line", "bar", "weather"],
  min: ["line", "bar", "weather"],
  max: ["line", "bar", "weather"],
  labels: ["bar", "weather"],
  segments: ["donut"],
  legend: ["line", "bar", "donut"],
  icon: ["weather"],
  night: ["weather"],
  condition: ["weather"],
  facts: ["weather"],
  marks: ["weather"],
  now: ["weather"],
  src: ["map"],
  width: ["map"],
  height: ["map"],
  replaySrc: ["map"],
  replayFrameMs: ["map"],
  replayHoldMs: ["map"],
} as const satisfies Record<string, readonly WidgetType[]>;

/** True if the type-specific patch field `key` applies to widgets of `type`. */
function fieldApplies(key: keyof typeof FIELD_TYPES, type: WidgetType): boolean {
  return (FIELD_TYPES[key] as readonly WidgetType[]).includes(type);
}

export interface Series {
  label?: string;
  values: number[];
  shade?: number;
}

export interface Segment {
  label: string;
  value: number;
  shade?: number;
}

export interface Fact {
  label: string;
  value: string;
}

export interface WidgetBase {
  type: WidgetType;
  id: string;
  title: string;
  w?: number;
  h?: number;
  description?: string;
  status: Status;
  detail?: string;
  updatedAt: string;
}

export interface TileWidget extends WidgetBase {
  type: "tile";
  value: string;
  unit?: string;
}

export interface LineWidget extends WidgetBase {
  type: "line";
  value?: string;
  unit?: string;
  series: Series[];
  min?: number;
  max?: number;
  legend?: boolean;
}

export interface BarWidget extends WidgetBase {
  type: "bar";
  value?: string;
  unit?: string;
  series: Series[];
  labels?: string[];
  min?: number;
  max?: number;
  legend?: boolean;
}

export interface DonutWidget extends WidgetBase {
  type: "donut";
  value?: string;
  unit?: string;
  segments: Segment[];
  legend?: boolean;
}

export interface WeatherWidget extends WidgetBase {
  type: "weather";
  /** Current temperature, preformatted; "" when unknown. */
  value: string;
  unit?: string;
  icon?: string;
  night?: boolean;
  condition?: string;
  facts?: Fact[];
  /** One series (the temperature), at most 24 values. */
  series: Series[];
  labels?: string[];
  marks?: string[];
  /** Index of the "now" point, 0-23. */
  now?: number;
  min?: number;
  max?: number;
}

export interface MapWidget extends WidgetBase {
  type: "map";
  /** e.g. "/api/map.gray?v=<16 hex>"; absent while there is no image. */
  src?: string;
  width: number;
  height: number;
  /** e.g. "/api/radar/replay.gray?v=<16 hex>"; absent while there is no replay (fewer than 2 frames). */
  replaySrc?: string;
  /** How long each replay frame is shown, ms (the device clamps it). */
  replayFrameMs?: number;
  /** How long the last replay frame is held, ms (the device clamps it). */
  replayHoldMs?: number;
}

export type Widget = TileWidget | LineWidget | BarWidget | DonutWidget | WeatherWidget | MapWidget;

export interface Page {
  id: string;
  title: string;
  cols?: number;
  rows?: number;
  /** Seconds between device polls of this page (docs/protocol.md); missing = the device default. */
  refreshSec?: number;
  widgets: Widget[];
}

export interface State {
  version: number;
  updatedAt: string;
  title: string;
  pages: Page[];
}

/**
 * Fields a caller may change on a widget. Omitted fields are left as they are.
 * `type` and `page` are only used when the widget is created. `null` for
 * w/h/min/max removes the field.
 */
export interface WidgetPatch {
  type?: WidgetType;
  page?: string;
  title?: string;
  value?: string;
  unit?: string;
  description?: string;
  status?: Status;
  detail?: string;
  w?: number | null;
  h?: number | null;
  series?: Series[];
  labels?: string[];
  segments?: Segment[];
  min?: number | null;
  max?: number | null;
  legend?: boolean;
  /** weather: empty string removes it. */
  icon?: string;
  night?: boolean;
  /** weather: empty string removes it. */
  condition?: string;
  /** weather: cut to 6; entries without a label are dropped. */
  facts?: Fact[];
  /** weather: cut to 24; a non-string becomes "". */
  marks?: string[];
  /** weather: an integer 0-23; anything else (or null) removes it. */
  now?: number | null;
  /** map: empty string or null removes it. */
  src?: string | null;
  /** map: cut to 1-1024. */
  width?: number;
  height?: number;
  /** map: empty string or null removes it. */
  replaySrc?: string | null;
  /** map: an integer >= 0 (ms); anything else (or null) removes it. */
  replayFrameMs?: number | null;
  replayHoldMs?: number | null;
}

export interface PageSpec {
  id: string;
  title: string;
  cols?: number;
  rows?: number;
  /** Poll period hint for the device; 0 or missing = none, else cut to LIMITS.min/maxRefreshSec. */
  refreshSec?: number;
}

export function isStatus(s: unknown): s is Status {
  return typeof s === "string" && (STATUSES as readonly string[]).includes(s);
}

/**
 * JSON.stringify, then escape every non-ASCII character as \uXXXX so the
 * payload is plain ASCII whatever text the tiles hold.
 */
export function toAsciiJson(value: unknown): string {
  return JSON.stringify(value).replace(
    /[\u007f-￿]/g,
    (c) => "\\u" + c.charCodeAt(0).toString(16).padStart(4, "0"),
  );
}

/** Key order of a widget on the wire (docs/protocol.md). */
const WIDGET_KEYS = [
  "type", "id", "title", "w", "h", "value", "unit", "description", "series", "labels",
  "segments", "min", "max", "legend", "icon", "night", "condition", "facts", "marks", "now",
  "src", "width", "height", "replaySrc", "replayFrameMs", "replayHoldMs", "status", "detail", "updatedAt",
] as const;

/** Every field any widget type can hold, used internally while patching. */
type AnyWidget = { -readonly [K in (typeof WIDGET_KEYS)[number]]?: unknown } & { id: string; type: WidgetType };

/** Copy a widget with keys in the fixed order of WIDGET_KEYS; undefined keys are left out. */
export function orderedWidget(w: Widget): Widget {
  const src = w as unknown as Record<string, unknown>;
  const out: Record<string, unknown> = {};
  for (const k of WIDGET_KEYS) if (src[k] !== undefined) out[k] = src[k];
  return out as unknown as Widget;
}

function clampInt(n: number, lo: number, hi: number): number {
  const t = Math.trunc(n);
  return Math.min(hi, Math.max(lo, Number.isFinite(t) ? t : lo));
}

function normShade(shade: unknown): number | undefined {
  return typeof shade === "number" && Number.isFinite(shade) ? clampInt(shade, 0, LIMITS.maxShade) : undefined;
}

/**
 * Cut series to the device limits: 3 series; line keeps the last 120 finite
 * values, bar the first 24; weather keeps 1 series of the first 24.
 */
function normSeries(series: Series[], type: WidgetType): Series[] {
  const count = type === "weather" ? 1 : LIMITS.maxSeries;
  return series.slice(0, count).map((s) => {
    const finite = s.values.filter((v) => typeof v === "number" && Number.isFinite(v));
    const values =
      type === "bar" ? finite.slice(0, LIMITS.maxBars)
      : type === "weather" ? finite.slice(0, LIMITS.maxWeatherPoints)
      : finite.slice(-LIMITS.maxLinePoints);
    const out: Series = s.label !== undefined ? { label: s.label, values } : { values };
    const shade = normShade(s.shade);
    if (shade !== undefined) out.shade = shade;
    return out;
  });
}

function normSegments(segments: Segment[]): Segment[] {
  return segments.slice(0, LIMITS.maxSegments).map((s) => {
    const out: Segment = {
      label: s.label ?? "",
      value: typeof s.value === "number" && Number.isFinite(s.value) && s.value > 0 ? s.value : 0,
    };
    const shade = normShade(s.shade);
    if (shade !== undefined) out.shade = shade;
    return out;
  });
}

function normFacts(facts: unknown[]): Fact[] {
  const out: Fact[] = [];
  for (const f of facts) {
    if (typeof f !== "object" || f === null) continue;
    const { label, value } = f as Record<string, unknown>;
    if (typeof label !== "string" || label === "") continue;
    out.push({ label, value: typeof value === "string" ? value : "" });
  }
  return out.slice(0, LIMITS.maxFacts);
}

/** First `max` entries; a non-string becomes "". */
function normStrings(list: unknown[], max: number): string[] {
  return list.slice(0, max).map((l) => (typeof l === "string" ? l : ""));
}

/**
 * Apply one patch to a widget copy, normalizing to the device limits.
 * Type-specific fields (FIELD_TYPES) are applied only to the matching types.
 */
function applyPatch(w: AnyWidget, patch: WidgetPatch): void {
  for (const key of ["title", "value", "unit", "description", "status", "detail"] as const) {
    if (!(key in patch)) continue;
    const v = patch[key];
    if (v === undefined || v === "") {
      // title, status and a tile's value are kept; the rest are optional and removed
      if (key === "title" || key === "status" || (key === "value" && w.type === "tile")) continue;
      // a weather value is required but may be empty (the device shows "--")
      if (key === "value" && w.type === "weather") w.value = "";
      else delete w[key];
    } else {
      w[key] = v;
    }
  }
  const spans = [["w", LIMITS.maxW], ["h", LIMITS.maxH]] as const;
  for (const [key, max] of spans) {
    if (!(key in patch)) continue;
    const v = patch[key];
    if (typeof v === "number") w[key] = clampInt(v, 1, max);
    else delete w[key];
  }
  for (const key of ["min", "max"] as const) {
    if (!(key in patch) || !fieldApplies(key, w.type)) continue;
    const v = patch[key];
    if (typeof v === "number" && Number.isFinite(v)) w[key] = v;
    else delete w[key];
  }
  if (patch.legend !== undefined && fieldApplies("legend", w.type)) w.legend = patch.legend;
  if (patch.series !== undefined && fieldApplies("series", w.type)) w.series = normSeries(patch.series, w.type);
  if (patch.labels !== undefined && fieldApplies("labels", w.type)) {
    w.labels = normStrings(patch.labels, w.type === "weather" ? LIMITS.maxWeatherPoints : LIMITS.maxBars);
  }
  if (patch.segments !== undefined && fieldApplies("segments", w.type)) w.segments = normSegments(patch.segments);
  // weather
  for (const key of ["icon", "condition"] as const) {
    if (!(key in patch) || !fieldApplies(key, w.type)) continue;
    const v = patch[key];
    if (typeof v === "string" && v !== "") w[key] = v;
    else delete w[key];
  }
  if (patch.night !== undefined && fieldApplies("night", w.type)) w.night = patch.night;
  if (patch.facts !== undefined && fieldApplies("facts", w.type)) w.facts = normFacts(patch.facts);
  if (patch.marks !== undefined && fieldApplies("marks", w.type)) w.marks = normStrings(patch.marks, LIMITS.maxWeatherPoints);
  if ("now" in patch && fieldApplies("now", w.type)) {
    const v = patch.now;
    if (typeof v === "number" && Number.isInteger(v) && v >= 0 && v < LIMITS.maxWeatherPoints) w.now = v;
    else delete w.now;
  }
  // map
  for (const key of ["src", "replaySrc"] as const) {
    if (!(key in patch) || !fieldApplies(key, w.type)) continue;
    const v = patch[key];
    if (typeof v === "string" && v !== "") w[key] = v;
    else delete w[key];
  }
  // Replay timing: kept as sent (the device clamps it, docs/protocol.md).
  for (const key of ["replayFrameMs", "replayHoldMs"] as const) {
    if (!(key in patch) || !fieldApplies(key, w.type)) continue;
    const v = patch[key];
    if (typeof v === "number" && Number.isInteger(v) && v >= 0) w[key] = v;
    else delete w[key];
  }
  // Each side is clamped here; width × height <= maxImageBytes is checked by
  // loadConfig (MAP_WIDTH/MAP_HEIGHT), since map widgets are set only by the
  // server (POST refuses them) and the size must match the served image.
  for (const key of ["width", "height"] as const) {
    const v = patch[key];
    if (typeof v === "number" && fieldApplies(key, w.type)) w[key] = clampInt(v, 1, LIMITS.maxImageSide);
  }
}

function newWidget(id: string, type: WidgetType, nowIso: string): AnyWidget {
  const w: AnyWidget = { type, id, title: id, status: "unknown", updatedAt: nowIso };
  if (type === "tile") w.value = "";
  else if (type === "donut") w.segments = [];
  else if (type === "weather") {
    w.value = "";
    w.series = [];
  } else if (type === "map") {
    w.width = 1;
    w.height = 1;
  } else w.series = [];
  return w;
}

/** Compare widgets ignoring updatedAt. */
function sameContent(a: AnyWidget, b: AnyWidget): boolean {
  const strip = (w: AnyWidget) => JSON.stringify(orderedWidget({ ...w, updatedAt: undefined } as unknown as Widget));
  return strip(a) === strip(b);
}

interface PageData {
  id: string;
  title: string;
  cols?: number;
  rows?: number;
  refreshSec?: number;
  /** Version at the last change of one of this page's widgets. */
  rev: number;
  widgets: Map<string, AnyWidget>;
}

export interface StoreOptions {
  title: string;
  /** Pages in display order. Defaults to one page `{id: "main", title: ""}`. */
  pages?: PageSpec[];
  /** First version number. Defaults to the current Unix time in seconds (see docs/protocol.md). */
  initialVersion?: number;
  now?: () => Date;
}

/**
 * Holds the dashboard state: ordered pages, each with ordered widgets. Emits
 * "change" with the new State after every update that actually changed something.
 */
export class Store extends EventEmitter<{ change: [State] }> {
  private version: number;
  private updatedAt: string;
  private readonly title: string;
  private readonly pages = new Map<string, PageData>();
  /** widget id -> page id */
  private readonly widgetPage = new Map<string, string>();
  private readonly now: () => Date;
  private cachedJson: string | undefined;
  /** Version at the last change of the page list (a page added after construction). */
  private structureRev: number;

  constructor(opts: StoreOptions) {
    super();
    this.setMaxListeners(0); // listeners are not bounded (one per server, plus tests)
    this.now = opts.now ?? (() => new Date());
    this.title = opts.title;
    this.version = opts.initialVersion ?? Math.floor(Date.now() / 1000);
    this.updatedAt = this.now().toISOString();
    this.structureRev = this.version;
    // pages beyond the device limit are left out
    for (const p of (opts.pages ?? [{ id: "main", title: "" }]).slice(0, LIMITS.maxPages)) this.addPage(p);
  }

  private addPage(spec: PageSpec): PageData {
    const page: PageData = { id: spec.id, title: spec.title, rev: this.version, widgets: new Map() };
    // 0 or missing = auto; values above the grid limit count as the limit
    if (spec.cols !== undefined && spec.cols >= 1) page.cols = clampInt(spec.cols, 1, LIMITS.maxCols);
    if (spec.rows !== undefined && spec.rows >= 1) page.rows = clampInt(spec.rows, 1, LIMITS.maxRows);
    if (spec.refreshSec !== undefined && spec.refreshSec >= 1) {
      page.refreshSec = clampInt(spec.refreshSec, LIMITS.minRefreshSec, LIMITS.maxRefreshSec);
    }
    this.pages.set(spec.id, page);
    return page;
  }

  getVersion(): number {
    return this.version;
  }

  /**
   * The ETag value (without quotes) for polling page `id`: `<id>.<rev>`, where
   * rev is the version at the last change of that page's widgets or of the
   * page list, whichever is later. Undefined for an unknown page.
   */
  getPageTag(id: string): string | undefined {
    const page = this.pages.get(id);
    return page && `${id}.${Math.max(page.rev, this.structureRev)}`;
  }

  getState(): State {
    return {
      version: this.version,
      updatedAt: this.updatedAt,
      title: this.title,
      pages: [...this.pages.values()].map((p) => {
        const out: Page = { id: p.id, title: p.title } as Page;
        if (p.cols !== undefined) out.cols = p.cols;
        if (p.rows !== undefined) out.rows = p.rows;
        if (p.refreshSec !== undefined) out.refreshSec = p.refreshSec;
        out.widgets = [...p.widgets.values()].map((w) => orderedWidget(w as unknown as Widget));
        return out;
      }),
    };
  }

  /** The state as compact ASCII JSON, cached per version. */
  getStateJson(): string {
    this.cachedJson ??= toAsciiJson(this.getState());
    return this.cachedJson;
  }

  hasWidget(id: string): boolean {
    return this.widgetPage.has(id);
  }

  getWidget(id: string): Widget | undefined {
    const w = this.findWidget(id);
    return w && orderedWidget(w as unknown as Widget);
  }

  private findWidget(id: string): AnyWidget | undefined {
    const pageId = this.widgetPage.get(id);
    return pageId === undefined ? undefined : this.pages.get(pageId)?.widgets.get(id);
  }

  /**
   * Why `patch` cannot be applied to widget `id`, or undefined if it can: a
   * type-specific field for another widget type (an existing widget keeps its
   * type), a new page beyond LIMITS.maxPages, or a new widget on a page that
   * already holds LIMITS.maxWidgetsPerPage.
   */
  patchError(id: string, patch: WidgetPatch): string | undefined {
    const old = this.findWidget(id);
    const type = old?.type ?? patch.type ?? "tile";
    for (const key of Object.keys(FIELD_TYPES) as (keyof typeof FIELD_TYPES)[]) {
      if (patch[key] !== undefined && !fieldApplies(key, type)) {
        return `${key} applies to ${FIELD_TYPES[key].join(", ")} widgets; ${id} is a ${type}`;
      }
    }
    if (old) return undefined;
    const pageId = patch.page ?? this.pages.keys().next().value ?? "main";
    const page = this.pages.get(pageId);
    if (!page && this.pages.size >= LIMITS.maxPages) {
      return `cannot create page ${pageId}: at most ${LIMITS.maxPages} pages`;
    }
    if (page && page.widgets.size >= LIMITS.maxWidgetsPerPage) {
      return `page ${pageId} already has ${LIMITS.maxWidgetsPerPage} widgets`;
    }
    return undefined;
  }

  /**
   * Apply several widget patches as one change: the version goes up by at most
   * one. Unknown ids create a new widget (title defaults to the id) on
   * `patch.page`, or on the first page. An unknown page is created with its id
   * as title. A new widget that would need a 9th page or a 33rd widget on
   * its page is skipped (see patchError); type-specific fields for another
   * widget type are ignored. Returns true if anything changed.
   */
  update(patches: Record<string, WidgetPatch>): boolean {
    const nowIso = this.now().toISOString();
    const changedPages = new Set<PageData>();
    let newPage = false;
    for (const [id, patch] of Object.entries(patches)) {
      const old = this.findWidget(id);
      if (!old && this.patchError(id, { page: patch.page })) continue;
      const next: AnyWidget = old ? structuredClone(old) : newWidget(id, patch.type ?? "tile", nowIso);
      applyPatch(next, patch);
      if (old && sameContent(old, next)) continue;
      next.updatedAt = nowIso;
      if (old) {
        const page = this.pages.get(this.widgetPage.get(id)!)!;
        page.widgets.set(id, next);
        changedPages.add(page);
      } else {
        const pageId = patch.page ?? this.pages.keys().next().value ?? "main";
        let page = this.pages.get(pageId);
        if (!page) {
          page = this.addPage({ id: pageId, title: pageId });
          newPage = true;
        }
        page.widgets.set(id, next);
        this.widgetPage.set(id, pageId);
        changedPages.add(page);
      }
    }
    const changed = changedPages.size > 0;
    if (changed) {
      this.version += 1;
      for (const page of changedPages) page.rev = this.version;
      if (newPage) this.structureRev = this.version;
      this.updatedAt = nowIso;
      this.cachedJson = undefined;
      this.emit("change", this.getState());
    }
    return changed;
  }

  setTile(id: string, patch: WidgetPatch): boolean {
    return this.update({ [id]: patch });
  }
}
