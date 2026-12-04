# Demo dashboard server

Small Node.js + TypeScript server that feeds the PocketBook PB627 e-ink
dashboard app with demo widgets on two pages: "Overview" (six tiles) and
"Trends" (line, donut and bar charts whose history updates every demo tick).
Two more pages follow, unless `WEATHER_SOURCE=off`: "Weather" (current
weather for Rzeszów from Open-Meteo, with an hourly chart) and "Weather map"
(a grayscale map of Podkarpackie with clouds, rain and snow, served as raw
gray bytes at `/api/map.gray`).
The wire format (protocol v2: `pages` → `widgets`) is described in
[`../docs/protocol.md`](../docs/protocol.md).

HTTP is built-in `node:http`. The one runtime dependency is `sharp`, which
composes the map. Dev dependencies: `typescript`, `tsx`, `@types/node`. Needs
Node.js 20.9 or newer.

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
| `API_TOKEN` | *(unset)* | When set, `POST /api/tiles/:id` needs `Authorization: Bearer <token>` (else `401`). GET endpoints stay open. Unset: POST is open and a warning is logged at start. Generate one with `openssl rand -hex 32`. |
| `PORT` | `8080` | TCP port |
| `HOST` | `0.0.0.0` | Bind address (all interfaces, so the device on the LAN can reach it) |
| `DEMO_INTERVAL_SEC` | `10` | Seconds between demo data changes; `0` fills the widgets once and never changes them |
| `DASHBOARD_TITLE` | `Demo dashboard` | `title` field of the state |
| `WEATHER_SOURCE` | `live` | `live` (Open-Meteo, RainViewer, EUMETView), `fixture` (fixed data from `fixtures/`, no outbound requests, both widgets complete before listening) or `off` (no weather and map pages; `/api/map.gray` is 404). Any other value is an error. |
| `WEATHER_LAT` | `50.04` | Latitude of the weather place |
| `WEATHER_LON` | `22.00` | Longitude of the weather place |
| `WEATHER_LABEL` | `Rzeszów, Podkarpackie` | Title of the weather widget |
| `WEATHER_TZ` | `Europe/Warsaw` | Time zone for the hours and HH:MM times |
| `WEATHER_REFRESH_SEC` | `600` | Seconds between forecast refreshes (min 60) |
| `MAP_REFRESH_SEC` | `600` | Seconds between map builds (min 60). The Open-Meteo grid inside it is fetched at most every 900 s (see below). |
| `MAP_WIDTH` | `734` | Map image width, 1-1024 |
| `MAP_HEIGHT` | `952` | Map image height, 304-1024 (the bottom 104 px are the legend, and at least 200 px of map must stay above it; 330-1024 with `RADAR_CREDITS`, whose radar legend is 130 px); width × height ≤ 786432. The radar image has the same size. |
| `MAP_BBOX` | `21.1,49.0,23.6,50.85` | `lonMin,latMin,lonMax,latMax`; widened around its centre to the map's aspect |
| `PAGE_REFRESH_SEC` | *(unset)* | Per-page poll period overrides, `id=seconds` comma-separated, e.g. `map=900,weather=900,overview=60` (each 10-86400). Replaces the page's `refreshSec` (defaults: overview 60, trends 300, weather 900, map 900). An unknown page id logs a warning; a bad value is an error. |
| `RADAR_CREDITS` | `0` | `1`/`true`/`yes`/`on` adds the credits row to the radar image (its legend grows from 102 to 130 px and the map area shrinks by 28 px); `0`/`false`/`no`/`off` leaves it out. The map image always shows the credits. |
| `MAP_CLOUDS` | `eumetsat` | Cloud layer: `eumetsat` (EUMETView cloud mask), `grid` (Open-Meteo `cloud_cover` ≥ 50 % on the 6 × 7 grid) or `off` (no cloud layer) |

Example: `PORT=9000 DEMO_INTERVAL_SEC=2 npm run dev`, or
`WEATHER_SOURCE=fixture npm run dev` to work offline.

## Weather and map

Both widgets start as `unknown` and are then refreshed on their own timers.
Status: `ok` after a refresh that worked; `warn` while refreshes fail and
older data is shown (weather `detail`: "Open-Meteo failed, data from HH:MM";
map `detail`: which layers are failing and the oldest time they last loaded,
e.g. "radar, clouds failed, data from 10:40"); `error` when there has been no
good data for 60 minutes. The map status is per layer: `warn` while any
layer it draws (radar, grid, clouds) is failing, `error` once a failing layer
has had no good data for 60 minutes (a layer that never loaded counts from
its first failure), and never `unknown` once an image is shown. An unknown
EUMETView slot time (see below) is also `warn`. A failed source is tried
again at the next interval only, never in a loop. The map widget's `src`
(`/api/map.gray?v=<hash>`) changes only when the pixels change. Each map
build logs the number of snow pixels (`map: N snow pixels`).

Map styling: clear 15 (white), cloud a flat gray 12. Precipitation is drawn as
black patterns over that (anchored to the image, so they line up and repeat
exactly): rain thin "/" lines every 8 px, heavy rain (≥ 35 dBZ) a denser "/"
and "\" crosshatch every 6 px, snow small "*" stars on a staggered 18 px
grid. The legend swatches show the same patterns. On top: the voivodeship
outline, 8 cities, the title, and a legend with each layer's own time ("Radar HH:MM · Clouds HH:MM ·
Model HH:MM", "n/a" for a layer that never loaded) and the credits.

To look at a map image:

```sh
curl -s -o /tmp/map.gray http://localhost:8080/api/map.gray
npm run map-png -- /tmp/map.gray /tmp/map.png          # width 734 by default
npm run map-png -- http://localhost:8080/api/map.gray /tmp/map.png   # size from the headers
```

### Sources, terms and credits

Requests carry the generic User-Agent `pbmonitor-server/0.1` and a 15 s timeout.

| Source | Used for | Terms / credit |
|---|---|---|
| [Open-Meteo](https://open-meteo.com/) forecast API | Weather widget; the 6 × 7 grid over the bbox (model time, snow fallback, `MAP_CLOUDS=grid`) | Free tier for non-commercial use; data CC BY 4.0. Credited as "Open-Meteo.com" in the weather `detail` and on the map. |
| [RainViewer](https://www.rainviewer.com/api.html) | Radar: the newest past frame, z7 512 px tiles, colour scheme 2 ("Universal Blue"), options `0_1` | Max zoom 7; at most 100 requests per IP per minute (one build = index + 4 tiles). Personal/educational use. Credited as "RainViewer". |
| [EUMETView](https://view.eumetsat.int/) WMS, layer `msg_fes:clm` (cloud mask) | Clouds (`MAP_CLOUDS=eumetsat`) | EUMETSAT Data Policy (not CC); no rate limits found. Credited as "© EUMETSAT <year>". Use `MAP_CLOUDS=grid` if these terms do not fit. |
| [polska-geojson](https://github.com/ppatrzyk/polska-geojson) (`assets/podkarpackie.geojson`) | Voivodeship outline | MIT, © 2019 Piotr Patrzyk; based on GUGiK data. Credited as "GUGiK/polska-geojson". See `assets/README.md`. |

The radar image leaves the credits out by default (`RADAR_CREDITS=0`) to give
the map area more room; the map page still shows them. The sources' terms
above ask for attribution (CC BY 4.0, the EUMETSAT Data Policy, RainViewer),
so set `RADAR_CREDITS=1` wherever the radar page is shown without the map page.

What the sources turned out to be (checked 2026-12-04). The RainViewer and EUMETView files in `fixtures/` are synthetic stand-ins with the same shape, not captures (see `fixtures/README.md`):

- **Open-Meteo forecast:** called with `timezone=Europe/Warsaw`, so times are
  local without an offset. `hourly.time` has 9 entries, from the current hour
  −4 to +4 (`now` = 4). `current` is based on 15-minute data
  (`current.interval` 900): `precipitation` (mm) and `snowfall` (cm) are sums
  over the preceding 15 minutes, hence the labels "Precip. 15 min" and
  "Snowfall 15 min". `snow_depth` is in metres (shown as cm).
- **Open-Meteo grid:** one call with comma lists of 42 points; the answer is
  an array in request order with positions snapped to the model grid, so cells
  are matched by position, not by coordinates. Open-Meteo bills each location
  as one call, so a grid fetch is 42 calls. It is therefore fetched at most
  every 900 s whatever `MAP_REFRESH_SEC` is (failed attempts count too), and
  the map builds in between reuse the cached grid. With the defaults (every
  second build, i.e. every 20 min) that is about 3,000 calls a day plus 144
  for the weather widget; even with both intervals at 60 s it stays near
  5,500, under the free tier's 10,000 a day.
- **RainViewer:** the index (`weather-maps.json`) has about 13 past frames 10
  minutes apart; `nowcast` and `satellite` were empty. RainViewer's colour table
  (`fixtures/rainviewer-colors.csv` keeps its layout) has 128 rain rows and an unlabelled second
  block of 128 rows, taken to be snow. Rain below 15 dBZ (semi-transparent) is
  ignored; opaque snow colours from 10 dBZ count as snow. The snow colours are
  inferred and were not seen on a snowy tile, so the map also marks snow where
  radar shows rain and the nearest grid cell has snowfall, or ≤ 0.5 °C with
  precipitation (and, when radar has no snow anywhere, wherever the grid has
  snowfall).
- **EUMETView cloud mask:** each build first reads the latest slot time of
  `msg_fes:clm` from the per-layer GetCapabilities
  (`/geoserver/msg_fes/clm/wms`, about 6.5 KB instead of ~280 KB for the whole
  server). Its time `Dimension` is one interval,
  `2020-09-01T00:00:00.000Z/<latest>/PT15M` (slots every 15 min); the end is
  used as `TIME=` for `GetMap` and as the clouds time in the legend, so an
  unchanged slot gives the same image and the same `src`. If the capabilities
  fail, `GetMap` is asked without `TIME` (the server default is also the
  latest slot), the legend shows the fetch time and the map is `warn`.
  Legend: blue = clear over water,
  green = clear over land, white = cloud. The mask is blocky (satellite
  pixels of a dozen map pixels or more). Errors come as HTTP 200 with an XML
  body and are rejected.
- **Boundary:** the outline reaches latitude 50.8205, which is why the
  default bbox goes to 50.85.
- **Fonts:** sharp renders the SVG text with fontconfig. "DejaVu Sans" is
  asked for first; on macOS it falls back to Helvetica. On a Linux host
  without any fonts, install e.g. `fonts-dejavu-core`.

## Endpoints

| Method | Path | |
|---|---|---|
| GET/HEAD | `/api/state` | Full state, `ETag` = version, `304` on `If-None-Match`. With `?page=<id>` the `ETag` is that page's tag (`"<id>.<rev>"`), so a `304` comes until that page changes |
| GET | `/api/health` | `{"ok":true}` |
| GET/HEAD | `/api/map.gray` | Map image, `width` × `height` bytes of 8-bit gray; `ETag` = hash, `304`, `503` before the first image, `404` when off |
| POST | `/api/tiles/:id` | Set a widget by hand (testing); not for types `weather`/`map` or the ids `weather`/`map`. Needs `Authorization: Bearer $API_TOKEN` when `API_TOKEN` is set |

## curl examples

```sh
# full state, with headers (note the ETag)
curl -i http://localhost:8080/api/state

# conditional poll: 304 while nothing changed
curl -i -H 'If-None-Match: "1796361172"' http://localhost:8080/api/state

# per-page poll: 304 until the weather page changes, whatever the other pages do
curl -i 'http://localhost:8080/api/state?page=weather'
curl -i -H 'If-None-Match: "weather.1796361172"' 'http://localhost:8080/api/state?page=weather'

# set a tile by hand (creates it if unknown); with API_TOKEN set, every POST
# below also needs: -H "Authorization: Bearer $API_TOKEN"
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

## Docker / deployment

`Dockerfile` builds a runtime image (Node 22, non-root, port 8080). For a
public VM see [`../deploy/hetzner/README.md`](../deploy/hetzner/README.md).

## Layout

- `src/index.ts` — entry point: config, demo timer, weather source, listen, shutdown
- `src/config.ts` — env parsing
- `src/state.ts` — `Store`: pages and widgets, normalization to the device limits, version and per-page revs, change events, ASCII-only JSON
- `src/demo.ts` — `DEMO_PAGES` and simulated tiles (CPU/RAM/Disk/Uptime/Build/Clock) and charts (CPU+RAM line, disk donut, requests bar, RAM line)
- `src/server.ts` — HTTP routes, ETag/304 (global and per page), `/api/map.gray`
- `src/weathersource.ts` — keeps the `weather` and `map` widgets up to date (timers, statuses, fixture mode)
- `src/weather.ts` — Open-Meteo forecast → weather widget
- `src/mapgeo.ts`, `src/mapsources.ts`, `src/mapcompose.ts`, `src/cities.ts` — map projection, layer fetchers with last-good caches, compositor
- `assets/` — the voivodeship outline; `fixtures/` — source answers for tests and fixture mode (Open-Meteo captured, the rest synthetic)
- `scripts/gray2png.ts` — `npm run map-png`
- `scripts/make-fixtures.ts` — `npm run make-fixtures`, regenerates the synthetic fixtures
- `test/` — `node:test` tests (store, limits, demo, state/304, per-page ETag, POST, weather, map, weather source); no network
