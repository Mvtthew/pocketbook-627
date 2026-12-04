import os from "node:os";
import { loadConfig } from "./config.js";
import { DEMO_PAGES, startDemo } from "./demo.js";
import { createServer } from "./server.js";
import { Store } from "./state.js";

const config = loadConfig();
const log = (msg: string) => console.log(`${new Date().toISOString()} ${msg}`);

const store = new Store({ title: config.title, pages: DEMO_PAGES });
const stopDemo = startDemo(store, config.demoIntervalSec);
const server = createServer(store, { pingSec: config.pingSec, log });

server.listen(config.port, config.host, () => {
  const addr = server.address();
  const port = typeof addr === "object" && addr ? addr.port : config.port;
  log(`listening on http://${config.host}:${port} (ping ${config.pingSec}s, demo every ${config.demoIntervalSec}s)`);
  if (config.host === "0.0.0.0" || config.host === "::") {
    for (const ifaces of Object.values(os.networkInterfaces())) {
      for (const i of ifaces ?? []) {
        if (i.family === "IPv4" && !i.internal) log(`  LAN: http://${i.address}:${port}/api/state`);
      }
    }
  }
});

function shutdown(signal: string): void {
  log(`${signal} received, shutting down`);
  stopDemo();
  server.close(() => process.exit(0));
  server.closeAllConnections(); // SSE connections would otherwise keep the process alive
  setTimeout(() => process.exit(0), 2000).unref();
}
process.on("SIGINT", () => shutdown("SIGINT"));
process.on("SIGTERM", () => shutdown("SIGTERM"));
