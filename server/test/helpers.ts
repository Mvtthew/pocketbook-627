import type { AddressInfo } from "node:net";
import { createServer, type ServerOptions } from "../src/server.js";
import { Store } from "../src/state.js";

export interface Harness {
  store: Store;
  base: string;
  close: () => Promise<void>;
}

/** Start a server on a free port with two tiles; `opts` adds server options (e.g. `mapImage`). */
export async function startHarness(opts: ServerOptions = {}): Promise<Harness> {
  const store = new Store({ title: "Test", initialVersion: 100 });
  store.update({
    cpu: { title: "CPU", value: "37", unit: "%", status: "ok" },
    build: { title: "Build", value: "passing", status: "ok", detail: "#1" },
  });
  const server = createServer(store, opts);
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
