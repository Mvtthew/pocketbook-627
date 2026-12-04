import http from "node:http";
import type { AddressInfo } from "node:net";
import { createServer, type ServerOptions } from "../src/server.js";
import { Store } from "../src/state.js";

export interface Harness {
  store: Store;
  base: string;
  close: () => Promise<void>;
}

/** Start a server on a free port with two tiles; `opts` adds server options (e.g. `mapImage`). */
export async function startHarness(pingSec = 15, opts: Omit<ServerOptions, "pingSec"> = {}): Promise<Harness> {
  const store = new Store({ title: "Test", initialVersion: 100 });
  store.update({
    cpu: { title: "CPU", value: "37", unit: "%", status: "ok" },
    build: { title: "Build", value: "passing", status: "ok", detail: "#1" },
  });
  const server = createServer(store, { ...opts, pingSec });
  await new Promise<void>((r) => server.listen(0, "127.0.0.1", r));
  const { port } = server.address() as AddressInfo;
  return {
    store,
    base: `http://127.0.0.1:${port}`,
    close: () =>
      new Promise<void>((r) => {
        server.closeAllConnections();
        server.close(() => r());
      }),
  };
}

export interface SseConn {
  status: number;
  headers: http.IncomingHttpHeaders;
  /** Resolves once the raw stream contains `pattern`; returns everything received so far. */
  waitFor: (pattern: string | RegExp, timeoutMs?: number) => Promise<string>;
  received: () => string;
  close: () => void;
}

/** Open an SSE connection with node:http so we see the raw bytes. */
export function openSse(url: string, headers: http.OutgoingHttpHeaders = {}): Promise<SseConn> {
  return new Promise((resolve, reject) => {
    const req = http.get(url, { headers: { Accept: "text/event-stream", ...headers } }, (res) => {
      let buf = "";
      const waiters: (() => void)[] = [];
      res.setEncoding("utf8");
      res.on("data", (c: string) => {
        buf += c;
        waiters.splice(0).forEach((w) => w());
      });
      const matches = (p: string | RegExp) => (typeof p === "string" ? buf.includes(p) : p.test(buf));
      resolve({
        status: res.statusCode ?? 0,
        headers: res.headers,
        received: () => buf,
        close: () => req.destroy(),
        waitFor: (pattern, timeoutMs = 2000) =>
          new Promise((ok, fail) => {
            const timer = setTimeout(() => fail(new Error(`timeout waiting for ${pattern}; got: ${JSON.stringify(buf)}`)), timeoutMs);
            const check = () => {
              if (matches(pattern)) {
                clearTimeout(timer);
                ok(buf);
              } else waiters.push(check);
            };
            check();
          }),
      });
    });
    req.on("error", (e) => {
      if ((e as NodeJS.ErrnoException).code !== "ECONNRESET") reject(e);
    });
  });
}

export function parseEvents(raw: string): { id?: string; event?: string; data?: string; retry?: string }[] {
  return raw
    .split("\n\n")
    .filter((block) => block.trim() !== "")
    .map((block) => {
      const ev: Record<string, string> = {};
      for (const line of block.split("\n")) {
        if (line.startsWith(":")) continue;
        const i = line.indexOf(":");
        ev[line.slice(0, i)] = line.slice(i + 1).replace(/^ /, "");
      }
      return ev;
    })
    .filter((ev) => Object.keys(ev).length > 0);
}
