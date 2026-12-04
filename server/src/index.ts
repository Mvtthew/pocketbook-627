import os from "node:os";
import { loadConfig, withPageRefresh } from "./config.js";
import { DEMO_PAGES, startDemo } from "./demo.js";
import { createServer } from "./server.js";
import { startRadar } from "./radarsource.js";
import { Store } from "./state.js";
import { startWeather, weatherPages } from "./weathersource.js";

const config = loadConfig();
const log = (msg: string) => console.log(`${new Date().toISOString()} ${msg}`);

const pages = withPageRefresh([...DEMO_PAGES, ...weatherPages(config)], config.pageRefreshSec);
for (const id of Object.keys(config.pageRefreshSec)) {
  if (!pages.some((p) => p.id === id)) log(`warning: PAGE_REFRESH_SEC names unknown page ${id}`);
}
const store = new Store({ title: config.title, pages });
const stopDemo = startDemo(store, config.demoIntervalSec);
const weather = startWeather(store, config, { log });
const radar = startRadar(store, config, { log, grid: weather.grid });
const server = createServer(store, {
  log,
  mapImage: weather.mapImage,
  radarImage: radar.image,
  replay: radar.replay,
  apiToken: config.apiToken,
});
if (config.apiToken === undefined) log("warning: API_TOKEN is not set, POST /api/tiles/:id is open to anyone who can reach the server");

// Fixture mode: all three widgets are complete before the server listens (device tests/integration.sh relies on it).
if (config.weatherSource === "fixture") await Promise.all([weather.ready, radar.ready]);

server.listen(config.port, config.host, () => {
  const addr = server.address();
  const port = typeof addr === "object" && addr ? addr.port : config.port;
  log(`listening on http://${config.host}:${port} (demo every ${config.demoIntervalSec}s, weather ${config.weatherSource})`);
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
  weather.stop();
  radar.stop();
  server.close(() => process.exit(0));
  server.closeAllConnections(); // idle keep-alive connections would otherwise delay the exit
  setTimeout(() => process.exit(0), 2000).unref();
}
process.on("SIGINT", () => shutdown("SIGINT"));
process.on("SIGTERM", () => shutdown("SIGTERM"));
