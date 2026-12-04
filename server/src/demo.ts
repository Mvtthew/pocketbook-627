import type { PageSpec, Status, Store, WidgetPatch } from "./state.js";

type Rng = () => number;

function clamp(n: number, lo: number, hi: number): number {
  return Math.min(hi, Math.max(lo, n));
}

function level(n: number, warn: number, error: number): Status {
  return n >= error ? "error" : n >= warn ? "warn" : "ok";
}

function formatUptime(sec: number): string {
  const d = Math.floor(sec / 86400);
  const h = Math.floor((sec % 86400) / 3600);
  const m = Math.floor((sec % 3600) / 60);
  if (d > 0) return `${d}d ${h}h`;
  if (h > 0) return `${h}h ${m}m`;
  return `${m}m ${Math.floor(sec % 60)}s`;
}

const BUILD_STEPS: { status: Status; value: string }[] = [
  { status: "ok", value: "passing" },
  { status: "warn", value: "flaky" },
  { status: "error", value: "failed" },
];

const RAM_TOTAL_GB = 16;
/** Samples kept for the line charts. */
const HISTORY = 60;
/** Ticks shown in the bar chart. */
const BAR_TICKS = 6;

/** Pages of the demo dashboard, in display order. */
export const DEMO_PAGES: PageSpec[] = [
  { id: "overview", title: "Overview", cols: 2, refreshSec: 60 },
  { id: "trends", title: "Trends", cols: 2, refreshSec: 300 },
];

function push<T>(arr: T[], v: T, max: number): void {
  arr.push(v);
  if (arr.length > max) arr.splice(0, arr.length - max);
}

const round1 = (n: number) => Math.round(n * 10) / 10;

/** Simulated metrics. Each call to next() returns patches for every demo tile. */
export class DemoSource {
  private cpu = 30;
  private ramGb = 6;
  private disk = 52;
  private tick = 0;
  private build = 100;
  private readonly cpuHist: number[] = [];
  private readonly ramPctHist: number[] = [];
  private readonly ramGbHist: number[] = [];
  private readonly okHist: number[] = [];
  private readonly errHist: number[] = [];

  constructor(
    private readonly rng: Rng = Math.random,
    private readonly now: () => Date = () => new Date(),
    private readonly startedAt: number = Date.now(),
  ) {}

  /** Patches for every demo widget on both pages; histories grow by one sample per call. */
  next(): Record<string, WidgetPatch> {
    const r = this.rng;
    this.cpu = clamp(this.cpu + (r() - 0.45) * 30, 3, 99);
    this.ramGb = clamp(this.ramGb + (r() - 0.5) * 1.5, 2, RAM_TOTAL_GB - 0.5);
    if (r() < 0.3) this.disk = clamp(this.disk + 1, 0, 99);
    if (this.disk >= 97) this.disk = 52; // "cleanup"
    const step = BUILD_STEPS[this.tick % BUILD_STEPS.length]!;
    if (this.tick % BUILD_STEPS.length === 0) this.build += 1;
    this.tick += 1;

    const now = this.now();
    const ramPct = (this.ramGb / RAM_TOTAL_GB) * 100;
    const upSec = Math.max(0, (now.getTime() - this.startedAt) / 1000);
    const iso = now.toISOString();

    const okReq = Math.round(80 + r() * 70);
    const errReq = Math.floor(r() * 9);
    push(this.cpuHist, Math.round(this.cpu), HISTORY);
    push(this.ramPctHist, Math.round(ramPct), HISTORY);
    push(this.ramGbHist, round1(this.ramGb), HISTORY);
    push(this.okHist, okReq, BAR_TICKS);
    push(this.errHist, errReq, BAR_TICKS);
    const n = this.okHist.length;
    const barLabels = Array.from({ length: n }, (_, i) => (i === n - 1 ? "now" : String(i - n + 1)));

    const cpuStatus = level(this.cpu, 70, 90);
    const ramStatus = level(ramPct, 75, 90);
    const diskStatus = level(this.disk, 80, 95);
    const ov = "overview";
    const tr = "trends";

    return {
      cpu: {
        page: ov,
        title: "CPU",
        value: Math.round(this.cpu).toString(),
        unit: "%",
        description: "all cores",
        status: cpuStatus,
      },
      ram: {
        page: ov,
        title: "RAM",
        value: this.ramGb.toFixed(1),
        unit: "GB",
        status: ramStatus,
        detail: `of ${RAM_TOTAL_GB} GB`,
      },
      disk: {
        page: ov,
        title: "Disk",
        value: this.disk.toFixed(0),
        unit: "%",
        status: diskStatus,
        detail: "/ (system)",
      },
      uptime: { page: ov, title: "Uptime", value: formatUptime(upSec), description: "since server start", status: "ok" },
      build: { page: ov, title: "Build", value: step.value, status: step.status, detail: `#${this.build} main` },
      clock: {
        page: ov,
        title: "Last update",
        value: iso.slice(11, 19),
        unit: "UTC",
        status: "ok",
        detail: iso.slice(0, 10),
      },
      cpu_hist: {
        page: tr,
        type: "line",
        title: "CPU and RAM",
        w: 2,
        value: Math.round(this.cpu).toString(),
        unit: "%",
        description: `last ${HISTORY} samples`,
        series: [
          { label: "CPU", values: [...this.cpuHist] },
          { label: "RAM", values: [...this.ramPctHist] },
        ],
        min: 0,
        max: 100,
        legend: true,
        status: cpuStatus,
      },
      disk_use: {
        page: tr,
        type: "donut",
        title: "Disk",
        value: this.disk.toFixed(0),
        unit: "%",
        segments: [
          { label: "used", value: this.disk },
          { label: "free", value: 100 - this.disk },
        ],
        legend: true,
        status: diskStatus,
      },
      requests: {
        page: tr,
        type: "bar",
        title: "Requests",
        description: "per demo tick",
        labels: barLabels,
        series: [
          { label: "ok", values: [...this.okHist], shade: 10 },
          { label: "errors", values: [...this.errHist], shade: 0 },
        ],
        min: 0,
        legend: true,
        status: errReq > 5 ? "warn" : "ok",
        detail: `${errReq} errors now`,
      },
      ram_hist: {
        page: tr,
        type: "line",
        title: "RAM",
        w: 2,
        value: this.ramGb.toFixed(1),
        unit: "GB",
        series: [{ label: "RAM GB", values: [...this.ramGbHist] }],
        min: 0,
        max: RAM_TOTAL_GB,
        status: ramStatus,
      },
    };
  }
}

/** Fill the store now and then every intervalSec seconds. Returns a stop function. */
export function startDemo(store: Store, intervalSec: number, source = new DemoSource()): () => void {
  store.update(source.next());
  if (intervalSec <= 0) return () => {};
  const timer = setInterval(() => store.update(source.next()), intervalSec * 1000);
  timer.unref();
  return () => clearInterval(timer);
}
