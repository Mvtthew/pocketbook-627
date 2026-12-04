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
  type State,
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

export interface ServerOptions {
  /** Seconds between `: ping` comments on SSE connections. */
  pingSec: number;
  /** Reconnect delay sent to SSE clients in the `retry:` field, in ms. */
  retryMs?: number;
  log?: (msg: string) => void;
  /**
   * The map image for GET /api/map.gray: the image, undefined before the
   * first one is built (503), or "off" when the server runs without the map
   * (404). Leaving the option out is the same as "off".
   */
  mapImage?: () => MapImage | undefined | "off";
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

function sseFrame(state: State | string, version: number): string {
  const data = typeof state === "string" ? state : toAsciiJson(state);
  return `id: ${version}\nevent: state\ndata: ${data}\n\n`;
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
  const retryMs = opts.retryMs ?? 5000;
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

  function handleState(req: IncomingMessage, res: ServerResponse): void {
    const version = store.getVersion();
    const etag = etagFor(version);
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

  function handleEvents(req: IncomingMessage, res: ServerResponse): void {
    req.socket.setNoDelay(true);
    req.socket.setTimeout(0);
    res.writeHead(200, {
      "Content-Type": "text/event-stream; charset=utf-8",
      "Cache-Control": "no-cache, no-transform",
      Connection: "keep-alive",
      "X-Accel-Buffering": "no",
    });
    res.flushHeaders();

    let first = `retry: ${retryMs}\n\n`;
    const lastId = req.headers["last-event-id"];
    const lastIdStr = Array.isArray(lastId) ? lastId[0] : lastId;
    const version = store.getVersion();
    if (lastIdStr?.trim() !== String(version)) {
      first += sseFrame(store.getStateJson(), version);
    }
    res.write(first);

    const onChange = (state: State) => {
      res.write(sseFrame(state, state.version));
    };
    store.on("change", onChange);
    const ping = setInterval(() => res.write(": ping\n\n"), opts.pingSec * 1000);

    const peer = `${req.socket.remoteAddress}:${req.socket.remotePort}`;
    log(`sse open ${peer} (last-event-id=${lastIdStr ?? "-"})`);
    const cleanup = () => {
      clearInterval(ping);
      store.off("change", onChange);
      log(`sse close ${peer}`);
    };
    res.on("close", cleanup);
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

  function handleMapImage(req: IncomingMessage, res: ServerResponse): void {
    const img = opts.mapImage?.() ?? (opts.mapImage ? undefined : "off");
    if (img === "off") return sendJson(res, 404, { error: "not found" });
    if (img === undefined) return sendJson(res, 503, { error: "map not ready" }, { "Retry-After": "30" });
    if (img.pixels.length !== img.width * img.height) {
      log(`error: map image is ${img.pixels.length} bytes, expected ${img.width}x${img.height}`);
      return sendJson(res, 503, { error: "map not ready" }, { "Retry-After": "30" });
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

  const server = http.createServer((req, res) => {
    const url = new URL(req.url ?? "/", "http://localhost");
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const method = req.method ?? "GET";
    const isGet = method === "GET" || method === "HEAD";

    if (path === "/api/state") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleState(req, res);
    }
    if (path === "/api/events") {
      if (method !== "GET") return methodNotAllowed(res, "GET");
      return handleEvents(req, res);
    }
    if (path === "/api/health") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return sendJson(res, 200, { ok: true });
    }
    if (path === "/api/map.gray") {
      if (!isGet) return methodNotAllowed(res, "GET, HEAD");
      return handleMapImage(req, res);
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

  // Long-lived SSE responses must not be cut by the default request timeout.
  server.requestTimeout = 0;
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
