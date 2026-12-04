# Demo dashboard server

Small Node.js + TypeScript server that feeds the PocketBook PB627 e-ink
dashboard app with demo widgets on two pages: "Overview" (six tiles) and
"Trends" (line, donut and bar charts whose history updates every demo tick).
The wire format (protocol v2: `pages` → `widgets`) is described in
[`../docs/protocol.md`](../docs/protocol.md).

No runtime dependencies (built-in `node:http`). Dev dependencies: `typescript`,
`tsx`, `@types/node`. Needs Node.js 20 or newer.

## Run

```sh
cd server
npm install
npm run dev        # tsx watch, restarts on change
# or
npm run build      # tsc -> dist/
npm start          # node dist/index.js
npm test           # node:test via tsx
```

On start it prints the LAN addresses the device can use, e.g.
`LAN: http://192.168.1.20:8080/api/state`.

## Configuration (environment)

| Variable | Default | Meaning |
|---|---|---|
| `PORT` | `8080` | TCP port |
| `HOST` | `0.0.0.0` | Bind address (all interfaces, so the device on the LAN can reach it) |
| `PING_SEC` | `15` | Seconds between `: ping` comments on SSE connections |
| `DEMO_INTERVAL_SEC` | `10` | Seconds between demo data changes; `0` fills the widgets once and never changes them |
| `DASHBOARD_TITLE` | `Demo dashboard` | `title` field of the state |

Example: `PORT=9000 DEMO_INTERVAL_SEC=2 npm run dev`

## Endpoints

| Method | Path | |
|---|---|---|
| GET/HEAD | `/api/state` | Full state, `ETag` = version, `304` on `If-None-Match` |
| GET | `/api/events` | SSE stream of `state` events plus `: ping` |
| GET | `/api/health` | `{"ok":true}` |
| POST | `/api/tiles/:id` | Set a widget by hand (testing) |

## curl examples

```sh
# full state, with headers (note the ETag)
curl -i http://localhost:8080/api/state

# conditional poll: 304 while nothing changed
curl -i -H 'If-None-Match: "1796361172"' http://localhost:8080/api/state

# SSE stream (-N turns off curl's buffering)
curl -N http://localhost:8080/api/events

# resume: no initial state if this is still the current version
curl -N -H 'Last-Event-ID: 1796361172' http://localhost:8080/api/events

# set a tile by hand (creates it if unknown)
curl -X POST -H 'Content-Type: application/json' \
  -d '{"value":"21.5","unit":"C","status":"warn","detail":"server room"}' \
  http://localhost:8080/api/tiles/temp

# a tile on its own page (the page is created if unknown)
curl -X POST -d '{"page":"lab","title":"Humidity","value":"48","unit":"%","status":"ok"}' \
  http://localhost:8080/api/tiles/humidity

# a 2-wide line chart with two series and a legend
curl -X POST -H 'Content-Type: application/json' \
  -d '{"type":"line","page":"lab","title":"Temperature","w":2,"value":"22","unit":"C",
       "description":"last 6 readings","min":15,"max":30,"legend":true,"status":"ok",
       "series":[{"label":"inside","values":[20,20.5,21,21.5,22,22]},
                 {"label":"outside","values":[16,17,17.5,18,17,16.5]}]}' \
  http://localhost:8080/api/tiles/temp_hist

# a donut
curl -X POST -d '{"type":"donut","page":"lab","title":"Storage","value":"70","unit":"%","legend":true,
  "segments":[{"label":"used 70%","value":70},{"label":"free","value":30}]}' \
  http://localhost:8080/api/tiles/storage

curl http://localhost:8080/api/health
```

## Layout

- `src/index.ts` — entry point: config, demo timer, listen, shutdown
- `src/config.ts` — env parsing
- `src/state.ts` — `Store`: pages and widgets, normalization to the device limits, version, change events, ASCII-only JSON
- `src/demo.ts` — `DEMO_PAGES` and simulated tiles (CPU/RAM/Disk/Uptime/Build/Clock) and charts (CPU+RAM line, disk donut, requests bar, RAM line)
- `src/server.ts` — HTTP routes, ETag/304, SSE
- `test/` — `node:test` tests (store, limits, demo, state/304, SSE, POST)
