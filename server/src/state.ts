import { EventEmitter } from "node:events";

export const STATUSES = ["ok", "warn", "error", "unknown"] as const;
export type Status = (typeof STATUSES)[number];

export const WIDGET_TYPES = ["tile", "line", "bar", "donut"] as const;
export type WidgetType = (typeof WIDGET_TYPES)[number];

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
} as const;

/** Widget types each type-specific patch field applies to; other fields apply to every type. */
export const FIELD_TYPES = {
  series: ["line", "bar"],
  min: ["line", "bar"],
  max: ["line", "bar"],
  labels: ["bar"],
  segments: ["donut"],
  legend: ["line", "bar", "donut"],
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

export type Widget = TileWidget | LineWidget | BarWidget | DonutWidget;

export interface Page {
  id: string;
  title: string;
  cols?: number;
  rows?: number;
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
}

export interface PageSpec {
  id: string;
  title: string;
  cols?: number;
  rows?: number;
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
  "segments", "min", "max", "legend", "status", "detail", "updatedAt",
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

/** Cut series to the device limits: 3 series; line keeps the last 120 finite values, bar the first 24. */
function normSeries(series: Series[], type: WidgetType): Series[] {
  return series.slice(0, LIMITS.maxSeries).map((s) => {
    const finite = s.values.filter((v) => typeof v === "number" && Number.isFinite(v));
    const values = type === "bar" ? finite.slice(0, LIMITS.maxBars) : finite.slice(-LIMITS.maxLinePoints);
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
      delete w[key];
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
  if (patch.labels !== undefined && fieldApplies("labels", w.type)) w.labels = patch.labels.slice(0, LIMITS.maxBars).map((l) => (typeof l === "string" ? l : ""));
  if (patch.segments !== undefined && fieldApplies("segments", w.type)) w.segments = normSegments(patch.segments);
}

function newWidget(id: string, type: WidgetType, nowIso: string): AnyWidget {
  const w: AnyWidget = { type, id, title: id, status: "unknown", updatedAt: nowIso };
  if (type === "tile") w.value = "";
  else if (type === "donut") w.segments = [];
  else w.series = [];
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

  constructor(opts: StoreOptions) {
    super();
    this.setMaxListeners(0); // one listener per SSE client
    this.now = opts.now ?? (() => new Date());
    this.title = opts.title;
    this.version = opts.initialVersion ?? Math.floor(Date.now() / 1000);
    this.updatedAt = this.now().toISOString();
    // pages beyond the device limit are left out
    for (const p of (opts.pages ?? [{ id: "main", title: "" }]).slice(0, LIMITS.maxPages)) this.addPage(p);
  }

  private addPage(spec: PageSpec): PageData {
    const page: PageData = { id: spec.id, title: spec.title, widgets: new Map() };
    // 0 or missing = auto; values above the grid limit count as the limit
    if (spec.cols !== undefined && spec.cols >= 1) page.cols = clampInt(spec.cols, 1, LIMITS.maxCols);
    if (spec.rows !== undefined && spec.rows >= 1) page.rows = clampInt(spec.rows, 1, LIMITS.maxRows);
    this.pages.set(spec.id, page);
    return page;
  }

  getVersion(): number {
    return this.version;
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
    let changed = false;
    for (const [id, patch] of Object.entries(patches)) {
      const old = this.findWidget(id);
      if (!old && this.patchError(id, { page: patch.page })) continue;
      const next: AnyWidget = old ? structuredClone(old) : newWidget(id, patch.type ?? "tile", nowIso);
      applyPatch(next, patch);
      if (old && sameContent(old, next)) continue;
      next.updatedAt = nowIso;
      if (old) {
        this.pages.get(this.widgetPage.get(id)!)!.widgets.set(id, next);
      } else {
        const pageId = patch.page ?? this.pages.keys().next().value ?? "main";
        const page = this.pages.get(pageId) ?? this.addPage({ id: pageId, title: pageId });
        page.widgets.set(id, next);
        this.widgetPage.set(id, pageId);
      }
      changed = true;
    }
    if (changed) {
      this.version += 1;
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
