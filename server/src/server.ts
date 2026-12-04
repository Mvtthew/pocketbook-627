import { timingSafeEqual } from "node:crypto";
import http, { type IncomingMessage, type ServerResponse } from "node:http";
import {
  isStatus,
  LIMITS,
  POST_TYPES,
  toAsciiJson,
  type PostType,
  type Segment,
  type Series,
  type Store,
  type WidgetPatch,
} from "./state.js";

/** The current map picture: `width` × `height` bytes of 8-bit gray (docs/protocol.md, GET /api/map.gray). */
export interface MapImage {
  pixels: Buffer;
  width: number;
  height: number;
  /** 16 lowercase hex digits (start of the SHA-256 of the pixels); also `v` in the map widget's `src`. */
  hash: string;
}

/**
 * The current radar replay strip (docs/protocol.md, GET /api/radar/replay.gray):
 * `count` frames of `width` × `height` pixels, oldest first, each
 * ceil(width × height / 2) bytes of gray4 (high nibble first).
 */
export interface ReplayStrip {
  /** The uncompressed strip: count × ceil(width × height / 2) bytes. */
  body: Buffer;
  /** gzip of `body`, sent when the request accepts gzip. */
  gzip: Buffer;
  /** 16 lowercase hex digits (start of the SHA-256 of `body`); also `v` in the widget's `replaySrc`. */
  hash: string;
  count: number;
  width: number;
  height: number;
}

/** Bytes of one gray4 replay frame. */
export function replayFrameBytes(width: number, height: number): number {
  return Math.ceil((width * height) / 2);
}

/** Frames a strip may hold (docs/protocol.md, Device limits). */
export const REPLAY_MIN_FRAMES = 2;
export const REPLAY_MAX_FRAMES = 24;

export interface ServerOptions {
  log?: (msg: string) => void;
  /**
   * The map image for GET /api/map.gray: the image, undefined before the
   * first one is built (503), or "off" when the server runs without the map
   * (404). Leaving the option out is the same as "off".
   */
  mapImage?: () => MapImage | undefined | "off";
  /** The radar still image for GET /api/radar.gray; same meaning as `mapImage`. */
  radarImage?: () => MapImage | undefined | "off";
  /**
   * The replay strip for GET /api/radar/replay.gray: the strip, undefined
   * while there are fewer than 2 frames (503), or "off" when the server runs
   * without the radar (404). Leaving the option out is the same as "off".
   */
  replay?: () => ReplayStrip | undefined | "off";
  /** When set, POST /api/tiles/:id needs `Authorization: Bearer <apiToken>` (else 401). */
  apiToken?: string;
}

const MAX_BODY_BYTES = 16 * 1024;
const TILE_ID_RE = /^[A-Za-z0-9_-]{1,64}$/;
const MAX_FIELD_LEN = 200;

export function etagFor(version: number): string {
  return `"${version}"`;
}

/** True if an If-None-Match header value matches the given ETag (weak comparison). */
export function ifNoneMatchHits(header: string | undefined, etag: string): boolean {
  if (!header) return false;
  return header.split(",").some((part) => {
    const t = part.trim().replace(/^W\//, "");
    return t === "*" || t === etag;
  });
}

function sendJson(res: ServerResponse, status: number, body: unknown, headers: http.OutgoingHttpHeaders = {}): void {
  const text = typeof body === "string" ? body : toAsciiJson(body);
  res.writeHead(status, {
    "Content-Type": "application/json; charset=utf-8",
    "Content-Length": Buffer.byteLength(text),
    "Cache-Control": "no-cache",
    ...headers,
  });
  res.end(text);
}

function readBody(req: IncomingMessage): Promise<string> {
  return new Promise((resolve, reject) => {
    const chunks: Buffer[] = [];
    let size = 0;
    req.on("data", (c: Buffer) => {
      size += c.length;
      if (size > MAX_BODY_BYTES) {
        reject(Object.assign(new Error("body too large"), { status: 413 }));
        req.destroy();
        return;
      }
      chunks.push(c);
    });
    req.on("end", () => resolve(Buffer.concat(chunks).toString("utf8")));
    req.on("error", reject);
  });
}

const isObj = (v: unknown): v is Record<string, unknown> => typeof v === "object" && v !== null && !Array.isArray(v);
const isNum = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

/** Check an optional label string; returns an error message or undefined. */
function checkLabel(v: unknown, what: string): string | undefined {
  if (v === undefined) return undefined;
  if (typeof v !== "string") return `${what} must be a string`;
  if (v.length > MAX_FIELD_LEN) return `${what} is longer than ${MAX_FIELD_LEN} characters`;
  return undefined;
}

function parseSeries(raw: unknown): Series[] | string {
  if (!Array.isArray(raw)) return "series must be an array of {label?, values: number[], shade?}";
  const out: Series[] = [];
  for (const [i, s] of raw.entries()) {
    if (!isObj(s)) return `series[${i}] must be an object`;
    const err = checkLabel(s.label, `series[${i}].label`);
    if (err) return err;
    if (!Array.isArray(s.values) || !s.values.every(isNum)) return `series[${i}].values must be an array of numbers`;
    if (s.shade !== undefined && !isNum(s.shade)) return `series[${i}].shade must be a number`;
    const item: Series = { values: s.values as number[] };
    if (s.label !== undefined) item.label = s.label as string;
    if (s.shade !== undefined) item.shade = s.shade as number;
    out.push(item);
  }
  return out;
}

function parseSegments(raw: unknown): Segment[] | string {
  if (!Array.isArray(raw)) return "segments must be an array of {label, value: number, shade?}";
  const out: Segment[] = [];
  for (const [i, s] of raw.entries()) {
    if (!isObj(s)) return `segments[${i}] must be an object`;
    const err = checkLabel(s.label, `segments[${i}].label`);
    if (err) return err;
    if (!isNum(s.value)) return `segments[${i}].value must be a number`;
    if (s.shade !== undefined && !isNum(s.shade)) return `segments[${i}].shade must be a number`;
    const item: Segment = { label: (s.label as string | undefined) ?? "", value: s.value };
    if (s.shade !== undefined) item.shade = s.shade as number;
    out.push(item);
  }
  return out;
}

/**
 * Validate a POST /api/tiles/:id body. Returns the patch or an error message.
 * Only shapes are checked here; the Store cuts values to the device limits.
 */
export function parseTilePatch(raw: unknown): WidgetPatch | string {
  if (!isObj(raw)) return "body must be a JSON object";
  const obj = raw;
  const patch: WidgetPatch = {};
  for (const key of ["title", "value", "unit", "detail", "description"] as const) {
    if (!(key in obj)) continue;
    let v = obj[key];
    if (typeof v === "number" || typeof v === "boolean") v = String(v);
    if (v === null) v = "";
    if (typeof v !== "string") return `${key} must be a string`;
    if (v.length > MAX_FIELD_LEN) return `${key} is longer than ${MAX_FIELD_LEN} characters`;
    patch[key] = v;
  }
  if ("status" in obj) {
    if (!isStatus(obj.status)) return "status must be one of ok, warn, error, unknown";
    patch.status = obj.status;
  }
  if ("type" in obj) {
    if (!(POST_TYPES as readonly unknown[]).includes(obj.type)) return `type must be one of ${POST_TYPES.join(", ")}`;
    patch.type = obj.type as PostType;
  }
  if ("page" in obj) {
    if (typeof obj.page !== "string" || !TILE_ID_RE.test(obj.page)) return "page must match [A-Za-z0-9_-]{1,64}";
    patch.page = obj.page;
  }
  for (const key of ["w", "h"] as const) {
    if (!(key in obj)) continue;
    const v = obj[key];
    if (v !== null && !(Number.isInteger(v) && (v as number) >= 1)) return `${key} must be an integer >= 1 or null`;
    patch[key] = v as number | null;
  }
  for (const key of ["min", "max"] as const) {
    if (!(key in obj)) continue;
    const v = obj[key];
    if (v !== null && !isNum(v)) return `${key} must be a number or null`;
    patch[key] = v as number | null;
  }
  if ("legend" in obj) {
    if (typeof obj.legend !== "boolean") return "legend must be a boolean";
    patch.legend = obj.legend;
  }
  if ("series" in obj) {
    const series = parseSeries(obj.series);
    if (typeof series === "string") return series;
    patch.series = series;
  }
  if ("labels" in obj) {
    const labels = obj.labels;
    if (!Array.isArray(labels)) return "labels must be an array of strings";
    for (const [i, l] of labels.entries()) {
      const err = checkLabel(l, `labels[${i}]`);
      if (err) return err;
    }
    patch.labels = labels as string[];
  }
  if ("segments" in obj) {
    const segments = parseSegments(obj.segments);
    if (typeof segments === "string") return segments;
    patch.segments = segments;
  }
  if (Object.keys(patch).length === 0) {
    return "nothing to set: give at least one of value, status, detail, title, unit, description, w, h, series, labels, segments, min, max, legend";
  }
  return patch;
}

export function createServer(store: Store, opts: ServerOptions): http.Server {
  const log = opts.log ?? (() => {});

  // The device rejects a state document over LIMITS.maxStateBytes as a whole
  // (docs/protocol.md, Device limits): warn when the state crosses that size.
  let oversize = false;
  const checkSize = () => {
    const bytes = store.getStateJson().length; // ASCII only: length = bytes
    if (bytes > LIMITS.maxStateBytes && !oversize) {
      log(`warning: state v${store.getVersion()} is ${bytes} bytes, over the device limit of ${LIMITS.maxStateBytes}`);
    } else if (bytes <= LIMITS.maxStateBytes && oversize) {
      log(`state v${store.getVersion()} is ${bytes} bytes, within the device limit again`);
    }
    oversize = bytes > LIMITS.maxStateBytes;
  };
  checkSize();
  store.on("change", checkSize);

  /**
   * GET/HEAD /api/state. With `?page=<id>` of a known page the ETag is that
   * page's tag (`"<id>.<rev>"`), so If-None-Match gives a 304 until that page
   * or the page list changes; otherwise it is the global version.
   */
  function handleState(req: IncomingMessage, res: ServerResponse, url: URL): void {
    const pageId = url.searchParams.get("page");
    const pageTag = pageId === null ? undefined : store.getPageTag(pageId);
    const etag = pageTag === undefined ? etagFor(store.getVersion()) : `"${pageTag}"`;
    if (ifNoneMatchHits(req.headers["if-none-match"], etag)) {
      res.writeHead(304, { ETag: etag, "Cache-Control": "no-cache" });
      res.end();
      return;
    }
    const json = store.getStateJson();
    if (req.method === "HEAD") {
      res.writeHead(200, {
        "Content-Type": "application/json; charset=utf-8",
        "Content-Length": Buffer.byteLength(json),
        "Cache-Control": "no-cache",
        ETag: etag,
      });
      res.end();
      return;
    }
    sendJson(res, 200, json, { ETag: etag });
  }

  async function handleSetTile(req: IncomingMessage, res: ServerResponse, id: string): Promise<void> {
    if (!TILE_ID_RE.test(id)) {
      sendJson(res, 400, { error: "tile id must match [A-Za-z0-9_-]{1,64}" });
      return;
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(await readBody(req));
    } catch (err) {
      const status = (err as { status?: number }).status ?? 400;
      sendJson(res, status, { error: status === 413 ? "body too large" : "body must be valid JSON" });
      return;
    }
    const patch = parseTilePatch(parsed);
    if (typeof patch === "string") {
      sendJson(res, 400, { error: patch });
      return;
    }
    const existing = store.getWidget(id);
    if (existing && (existing.type === "weather" || existing.type === "map")) {
      sendJson(res, 400, { error: `widget ${id} is managed by the server` });
      return;
    }
    const rejected = store.patchError(id, patch);
    if (rejected) {
      sendJson(res, 400, { error: rejected });
      return;
    }
    const created = !store.hasWidget(id);
    store.setTile(id, patch);
    log(`widget ${id} set via POST`);
    sendJson(res, created ? 201 : 200, { version: store.getVersion(), tile: store.getWidget(id) });
  }

  /** GET/HEAD of an 8-bit gray image (/api/map.gray, /api/radar.gray). */
  function handleGrayImage(
    req: IncomingMessage,
    res: ServerResponse,
    get: (() => MapImage | undefined | "off") | undefined,
    what: string,
  ): void {
    const img = get ? get() : "off";
    const notReady = () => sendJson(res, 503, { error: `${what} not ready` }, { "Retry-After": "30" });
    if (img === "off") return sendJson(res, 404, { error: "not found" });
    if (img === undefined) return notReady();
    if (img.pixels.length !== img.width * img.height) {
      log(`error: ${what} image is ${img.pixels.length} bytes, expected ${img.width}x${img.height}`);
      return notReady();
    }
    const etag = `"${img.hash}"`;
    if (ifNoneMatchHits(req.headers["if-none-match"], etag)) {
      res.writeHead(304, { ETag: etag, "Cache-Control": "no-cache" });
      res.end();
      return;
    }
    res.writeHead(200, {
      "Content-Type": "application/octet-stream",
      "Content-Length": img.pixels.length,
      ETag: etag,
      "X-Image-Width": String(img.width),
      "X-Image-Height": String(img.height),
      "Cache-Control": "no-cache",
    });
    if (req.method === "HEAD") res.end();
    else res.end(img.pixels);
  }

  /** GET/HEAD /api/radar/replay.gray: the gray4 strip, gzip only when accepted. */
  function handleReplay(req: IncomingMessage, res: ServerResponse): void {
    const strip = opts.replay ? opts.replay() : "off";
    const notReady = () => sendJson(res, 503, { error: "replay not ready" }, { "Retry-After": "30" });
    if (strip === "off") return sendJson(res, 404, { error: "not found" });
    if (strip === undefined) return notReady();
    const expected = strip.count * replayFrameBytes(strip.width, strip.height);
    if (strip.count < REPLAY_MIN_FRAMES || strip.count > REPLAY_MAX_FRAMES || strip.body.length !== expected) {
      log(`error: replay strip is ${strip.body.length} bytes for ${strip.count} frames of ${strip.width}x${strip.height}`);
      return notReady();
    }
    const etag = `"${strip.hash}"`;
    if (ifNoneMatchHits(req.headers["if-none-match"], etag)) {
      res.writeHead(304, { ETag: etag, "Cache-Control": "no-cache", Vary: "Accept-Encoding" });
      res.end();
      return;
    }
    const gzip = /\bgzip\b/.test(String(req.headers["accept-encoding"] ?? ""));
    const body = gzip ? strip.gzip : strip.body;
    const headers: http.OutgoingHttpHeaders = {
      "Content-Type": "application/octet-stream",
      "Content-Length": body.length,
      ETag: etag,
      "X-Image-Width": String(strip.width),
      "X-Image-Height": String(strip.height),
      "X-Frame-Count": String(strip.count),
      "X-Frame-Format": "gray4",
      "Cache-Control": "no-cache",
      Vary: "Accept-Encoding",
    };
    if (gzip) headers["Content-Encoding"] = "gzip";
    res.writeHead(200, headers);
    if (req.method === "HEAD") res.end();
    else res.end(body);
  }

  const server = http.createServer((req, res) => {
    const url = new URL(req.url ?? "/", "http://localhost");
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const method = req.method ?? "GET";
    const isGet = method === "GET" || method === "HEAD";

    if (path === "/api/state") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleState(req, res, url);
    }
    if (path === "/api/health") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return sendJson(res, 200, { ok: true });
    }
    if (path === "/api/map.gray") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleGrayImage(req, res, opts.mapImage, "map");
    }
    if (path === "/api/radar.gray") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleGrayImage(req, res, opts.radarImage, "radar");
    }
    if (path === "/api/radar/replay.gray") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleReplay(req, res);
    }
    const m = /^\/api\/tiles\/([^/]+)$/.exec(path);
    if (m) {
      if (method !== "POST") return methodNotAllowed(res, "POST");
      if (opts.apiToken !== undefined && !bearerMatches(req.headers.authorization, opts.apiToken)) {
        return sendJson(res, 401, { error: "unauthorized" }, { "WWW-Authenticate": 'Bearer realm="pbmonitor"' });
      }
      let id: string;
      try {
        id = decodeURIComponent(m[1]!);
      } catch {
        return sendJson(res, 400, { error: "bad tile id" });
      }
      handleSetTile(req, res, id).catch((err) => {
        log(`error: ${String(err)}`);
        if (!res.headersSent) sendJson(res, 500, { error: "internal error" });
        else res.destroy();
      });
      return;
    }
    sendJson(res, 404, { error: "not found" });
  });

  server.on("close", () => store.off("change", checkSize));
  return server;
}

/** True when the Authorization header carries `Bearer <token>`; compared in constant time. */
export function bearerMatches(header: string | undefined, token: string): boolean {
  const m = /^Bearer[ ]+(\S+)\s*$/i.exec(header ?? "");
  if (!m) return false;
  const given = Buffer.from(m[1]!, "utf8");
  const want = Buffer.from(token, "utf8");
  // timingSafeEqual throws on different lengths; the length itself is not secret.
  return given.length === want.length && timingSafeEqual(given, want);
}

function methodNotAllowed(res: ServerResponse, allow: string): void {
  sendJson(res, 405, { error: "method not allowed" }, { Allow: allow });
}
