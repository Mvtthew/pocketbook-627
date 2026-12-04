# Weather radar page: implementation plan (docs/radar-plan.md)

## 0. Approach

A new page, `radar` ("Radar", `cols` 1, `rows` 1, `refreshSec` 60). It holds one widget of type **`map`** (id `radar`) with one new optional field, **`replaySrc`**. Reusing `map` means the still image goes through the existing path unchanged: `src`/`width`/`height`, the image worker, "only while the page is shown", `map_draw`. An old device binary still shows the still image and ignores `replaySrc`.

- **Still image**: `GET /api/radar.gray`, 734×864 8-bit gray, with the same rules as `/api/map.gray`. It shows clouds, rain/heavy/snow and wind streamlines, with a legend for precipitation, wind and times.
- **Replay**: one strip, `GET /api/radar/replay.gray?v=<hash>`, holding N full-size frames (oldest first), **4-bit packed** (16 grays fit exactly: nibble × 17). It is gzip-compressed only when the request sends `Accept-Encoding: gzip`. The device downloads it **only on a tap, only while the radar page is shown**, and only when `replaySrc` differs from the strip it already has. It does not retry by itself (the user taps again), and the download is cancelled when the page is left.
  - Why one strip rather than one request per frame: the frames are one consistent set even when the ring changes mid-replay, there is one request and one header check, the radio is busy for one short burst, and caching is simple (the same `replaySrc` means no download on a second tap).
  - Size: about 317 KB per frame packed, about 4.1 MB for 13 frames. gzip should cut that several times over (not measured).
- **Playback** (UI thread, its own timer): oldest frame first, about 1 frame per second. Each frame is unpacked into one 8 bpp bitmap, drawn at the widget rectangle, and pushed with `PartialUpdate` over the bounding box of the pixels that changed since the previous frame. Never `DynamicUpdate` or `PartialUpdateBW`. The last frame is held 2 s, then `render(1)` (FullUpdate) returns to the still image.
- **Labels**: every frame carries its own time label, baked in by the server, e.g. "08:30" and "-1:50", plus progress dots. The device formats no numbers.
- **Server**: polls the RainViewer index (and the EUMETView capabilities) every 60 s and fetches tiles only for new frames. The wind comes from the Open-Meteo grid, **shared with the map page** (one fetch at most every 15 min; adding wind to the existing request does not change the call weight, so about 4.2k calls a day stay within the 10k/day limit).
  - A ring of the last 2 h of frames (at most 16 entries, about 12 MB) holds each frame's layers plus its composed frame, packed.
  - The still image is the newest frame without replay labels.
- **Wind rendering**: Jobard–Lefer evenly spaced streamlines on a Catmull-Rom interpolated u/v field. Lines are split into tapered "comet" segments with arrowheads. Width and gray follow 4 speed classes; a white casing keeps the lines readable over precipitation; the legend shows samples (§J2).

**Decisions confirmed by main, recorded as assumptions the user can change:**
- **(A)** The replay uses the current wind, drawn the same in every frame, so only rain, clouds and the label move. This is calm to watch and keeps the partial updates small.
- Wind unit **km/h** (user decision), kept in one place (`WIND_UNIT` in `wind.ts`). Data stays m/s internally; convert only for display and class thresholds.

**Research folded in:**
- RainViewer free tier: the past 2 h at 10-min steps (13 frames), z ≤ 7, scheme 2 only, 100 requests/IP/min, attribution required.
- EUMETView: `msg_fes:clm` every 15 min; no rapid-scan cloud mask.
- Open-Meteo: `wind_speed_10m`, `wind_direction_10m` with `wind_speed_unit=ms` (no u/v, so the server computes them). Cost is about one call per location.
- No free composite source for precipitation type, so snow is **pluggable** (§J3 `PrecipTypeSource`). The default is RainViewer's snow colours (option `_1`, unverified on the free tier) plus the existing grid fallback (`snowFallback`).

## Order and parallelism

```
J1 protocol ──┬─ J2 server wind.ts (pure) ───────┐
              ├─ J3 server layers/history/compose ┼─ J5 server wiring ─┐
              ├─ J4 server state+HTTP ────────────┘                    │
              ├─ J6 device pure (state, replay.c) ─ J7 device net ─────┴─ J8 device UI ─ J10 acceptance
              └─ J9 (optional, early) device spike: gray PartialUpdate timing
```

- **J2, J3, J4 and J6 touch disjoint files** and can run at the same time once J1 is merged. J3 codes against the J2 signatures below; its tests that need real streamlines pass once J2 is in.
- J5 needs J2, J3 and J4. J7 needs J6, and needs J5 for its integration step (its unit part does not). J8 needs J6 and J7.
- J9 needs the user and the device. It can run at any time and informs the tuning in J8.

Done-check for every job (CLAUDE.md): no compiler or `tsc` warnings, `npm test` and `npm run typecheck` in `server/`, `./build.sh host` (ctest, also under ASan/UBSan, and TSan for net code), `tests/integration.sh`, and `./build.sh device` (Docker Desktop must be running; ask the user to start it). Jobs that touch only the server still run the device host tests and integration, since the protocol is shared.

---

## J1. Protocol: `docs/protocol.md` (first, small)

Files: `docs/protocol.md` only.

- **Common widget fields / key order**: add `replaySrc` after `height`.
- **`### map`**: new optional field `replaySrc`: a string with the same rules as `src` (starts with `/`, ASCII, at most 255 bytes; otherwise it is ignored, not cut). It is present only when the server has at least 2 frames. It changes when the strip's bytes change, and only then.
- **Device behaviour**:
  - A tap below the header on a page whose image map (the `state_find_image_on_page` widget) has `replaySrc` starts a replay.
  - The device downloads `<server_url><replaySrc>` only then, only while that page is shown, and only when it differs from the strip it holds. It aborts the download when the page is left. There is no automatic retry.
  - It plays the frames oldest first at about 1 per second using gray partial updates, holds the last frame about 2 s, then does a full refresh back to the still image.
  - A tap, or a page key, during the replay stops it.
  - While the strip downloads, the device shows "Loading replay". An error is shown for about 3 s, then the still image returns.
- **New section `GET /api/radar/replay.gray`**:
  - `200` body: `X-Frame-Count` frames, oldest first. Each frame is `ceil(width×height/2)` bytes: pixels in row-major order, two per byte, **high nibble first**, gray = nibble × 17. If the pixel count is odd, the last low nibble is 0.
  - Headers: `Content-Type: application/octet-stream`, `Content-Length`, `ETag: "<16 hex>"` (the same as `v`), `X-Image-Width`, `X-Image-Height` (equal to the widget's `width`/`height`), `X-Frame-Count` (2–24), `X-Frame-Format: gray4`, `Cache-Control: no-cache`, `Vary: Accept-Encoding`.
  - `Content-Encoding: gzip` only if the request sent `Accept-Encoding` containing `gzip`. Otherwise the body is never compressed.
  - Other answers: `304` on `If-None-Match`; `HEAD`; `503 {"error":"replay not ready"}` with `Retry-After: 30` while there are fewer than 2 frames; `404` when the radar is off; `405` with `Allow: GET, HEAD`.
  - Device rules: accept only a `200` whose decoded length is exactly frames × frame bytes, whose `X-Frame-Count` is present and within 2–`PBM_REPLAY_MAX_FRAMES`, and whose dimension headers equal the widget's. Anything else is an error.
- **`GET /api/radar.gray`**: "as `/api/map.gray`, for the radar widget", with `503 {"error":"radar not ready"}`.
- **Device limits** table:
  - Replay frames: 2–24.
  - Replay frame size: the widget's `width`×`height`.
  - Replay body: at most 24 × 393216 bytes decoded.
  - `replaySrc`: 255 bytes (a longer one is ignored).
- **"Weather and map pages"** becomes "Weather, map and radar pages":
  - The `radar` page (`refreshSec` 60) and the `radar` widget.
  - The env variables `RADAR_POLL_SEC` (default 60, minimum 30) and `RADAR_HISTORY_MIN` (default 120, range 20–180).
  - Statuses work as for the map.
  - Credits: RainViewer, © EUMETSAT, Open-Meteo.com, GUGiK/polska-geojson.
  - The fixture mode content.
- `refreshSec` line: "the demo server sends ... map 900, radar 60".
- `POST` section: a widget of type `map` (which includes radar) is rejected (no wording change needed beyond naming radar).

Tests: none (documentation). Done-check: reviewed against §J4/§J6 field names.

---

## J2. Server: wind field and streamlines, `server/src/wind.ts` (new, pure) + `server/test/wind.test.ts`

Files: `server/src/wind.ts`, `server/test/wind.test.ts`. Reuses `pxToLonLat`/`MercBox` (`mapgeo.ts:65`) and the `GridData` type (`mapsources.ts:52`; J3 adds `windSpeed`/`windDir` to `GridCell`, so J2 declares a minimal local input type, `{cols, rows, cells: {lon, lat, windSpeed, windDir}[]}`, which `GridData` satisfies).

**Public interface** (J3 and J5 code against this):

```ts
export const WIND_UNIT = { label: "km/h", perMs: 3.6 } as const;          // the one place to change the display unit
export const WIND_CLASSES: readonly { min: number; width: number; level: number }[]; // min in display unit, ascending
export const WIND = { dSep: 36, dTestRatio: 0.5, step: 2, vMin: 0.5, maxLen: 900, minLen: 40, cometLen: 150, casing: 1.5 } as const;
export interface WindField { at(x: number, y: number): [vx: number, vy: number] | null } // screen px/s direction, m/s magnitude
export function windField(grid: WindGrid, fitted: MercBox, w: number, h: number): WindField;
export interface Streamline { pts: Float32Array /* x,y pairs, downstream order */; speeds: Float32Array /* m/s per point */ }
export function streamlines(field: WindField, w: number, h: number, opts?: Partial<typeof WIND>): Streamline[];
export function windSvg(lines: Streamline[]): string;            // <g> of comet polygons, for composition
export function windLegendSvg(x: number, y: number, fontFamily?: string): string; // samples + labels "<3", "3-7", ... + WIND_UNIT.label
export function windSummary(grid: WindGrid): string;            // e.g. "max 40 km/h from W", preformatted
```

**Algorithm:**

1. **u/v**: for each cell, with meteorological "from" direction θ: `u = −s·sin θ`, `v = −s·cos θ` (east and north components, m/s). Always request m/s (J3 adds `wind_speed_unit=ms`) and convert only for display.
2. **Interpolation**: Catmull-Rom (bicubic) of u and v separately in grid-index space. Grid points are regular in lon/lat (`gridPoints`, `mapsources.ts:240`). Indices are clamped at the edges, so the area `fitBbox` widens past the grid bbox gets constant extrapolation.
   - For speed, precompute a lattice every 8 px over the map area: px → lon/lat via `pxToLonLat` → (u, v). `at()` then interpolates bilinearly on that lattice.
   - Screen velocity is `(u, −v)` (y grows down). Mercator is conformal, so directions are kept.
3. **Integration**: arc-length parametrisation on the unit direction, step `h = 2 px`, RK2 midpoint (RK4 is optional; the field is smooth). A line stops when:
   - it leaves the map area;
   - the speed is below `vMin`;
   - it comes within `d_test = 0.5·d_sep` of another line's sample (spatial hash with cells `d_sep` in size, checking a 3×3 neighbourhood);
   - it comes within `d_test` of one of its own samples more than `2·d_sep/h` steps back (stops loops);
   - its length reaches `maxLen`.
   Each seed is integrated both ways (backward, then forward), and the result is stored in downstream order. Lines shorter than `minLen` are dropped.
4. **Seeding (Jobard–Lefer 1997)**: the first seed is the centre of the map area. Lines are processed in FIFO order. For each line, candidate seeds are taken every `d_sep/2` of arc length at ±`d_sep` along the normal. A candidate is accepted if it is inside the area, its speed is at least `vMin`, and every existing sample is at least `d_sep` away. Each accepted line is enqueued.
   When the queue empties, a lattice of candidates every `d_sep` (row-major) is tried, to fill regions cut off by calm areas; this is a known gap of the plain algorithm.
   Everything is **deterministic**: no `Math.random`, fixed order. The same grid gives the same lines, the same pixels and the same hash. This matters because `src` changes only when the pixels change.
5. **Drawing ("comets")**:
   - Each line is cut into pieces of about `cometLen` (150 px) of arc length, with 8 px gaps. A line shorter than that is one comet.
   - The class of a comet comes from its mean speed converted with `WIND_UNIT`. Each comet is a filled polygon: half-width `W·(0.2 + 0.8·t)` from tail (t = 0) to head (t = 1), where `W = class.width / 2`. It ends in an arrowhead triangle 3.2·W long and 1.9·W half-wide at the downstream end.
   - Every polygon gets a white casing via `stroke="#fff" stroke-width=2·casing paint-order="stroke"`, so the lines stay readable over hatched or filled precipitation.
   - Classes in km/h, the display unit (tunable, in one constant):

     | Speed (km/h) | Width | Gray level |
     |---|---|---|
     | below 10 | 1.4 px | 6 (0x666666) |
     | 10–25 | 2.2 px | 0 |
     | 25–45 | 3.4 px | 0 |
     | 45 and above | 5 px | 0 |

     Speed is encoded twice, by weight and, for light wind, by gray. That survives 16-level quantisation, and anti-aliased edges quantise to neighbouring levels, which is fine.
   - Why this reads well on e-ink: evenly spaced lines carry direction everywhere without arrow clutter; tapered comets with heads show direction without animation; weight shows speed at a glance; and the white casing separates the wind from precipitation. About 20 lines across 734 px is readable at arm's length on a 212 dpi panel. `dSep` is the main thing to tune after a photo on the device.
6. **Legend**: 4 sample comets about 44 px long with heads, labels `"<10"`, `"10-25"`, `"25-45"`, `">45 km/h"`, built from `WIND_CLASSES` and `WIND_UNIT` (no literals elsewhere). `windSummary` gives the strongest cell's speed and its cardinal direction (8-point compass).

**Tests (`wind.test.ts`):**
- Conversion: wind from N (θ = 0) gives screen `vy > 0, vx ≈ 0`; wind from W gives `vx > 0`.
- Interpolation returns the node values at the nodes, and a constant field stays constant everywhere, including the extrapolated border.
- Uniform field: all lines straight and parallel, the distance between neighbouring lines in `[d_test, 1.6·d_sep]`, no two samples of different lines closer than `d_test − step`.
- Vortex field: lines terminate (length at most `maxLen`) and none crosses another.
- A calm grid (all speeds below `vMin`) gives 0 lines.
- Determinism: two runs give deep-equal output.
- Comet heads lie downstream: for a west wind, the head x is greater than the tail x.
- The taper width grows monotonically along a comet.
- Legend text uses `WIND_UNIT.label`; changing `perMs` changes the labels and the class choice (tested with a local copy of the classes).
- Performance: on the fixture-like grid, `streamlines` finishes in under 200 ms.

---

## J3. Server: radar layers, history ring, frame composition

Files:
- `server/src/mapsources.ts`
- `server/src/mapcompose.ts` (exports only)
- new `server/src/precip.ts`
- new `server/src/radarhistory.ts`
- new `server/src/radarcompose.ts`
- `server/fixtures/open-meteo-grid.json` + `server/fixtures/README.md`
- `server/scripts/make-fixtures.ts` (only if wind is synthesised)
- optional `server/scripts/check-rainviewer-snow.ts`
- tests: `server/test/mapcompose.test.ts` (grid wind), new `server/test/radarhistory.test.ts`, new `server/test/radarcompose.test.ts`

**mapsources.ts:**
- Split `fetchRadar` (line 99) into:
  - `fetchRadarIndex(fetchFn): Promise<{host: string; frames: {time: Date; path: string}[]}>`: all `radar.past`, oldest first.
  - `fetchRadarFrame(host, path, fitted, w, h, fetchFn): Promise<RgbaImage>`: the tile loop and the cut and resize, unchanged.
  - `fetchRadar` stays as a thin wrapper (the newest frame), so the map page is unchanged.
  - The tile options string becomes a constant `RADAR_TILE_OPTS = "0_1"` (smooth 0, snow 1).
- `GridCell`: add `windSpeed` (m/s) and `windDir` (degrees, from). `gridUrl` (line 254) adds `wind_speed_10m,wind_direction_10m` to `current=` and `&wind_speed_unit=ms`. `parseGrid` (line 271) reads them with `num()`. That is still 7 variables and 42 locations, so the call weight is the same.
- `fetchClouds` (line 216): add an optional `slot?: string` argument. When given, it skips the capabilities request and asks GetMap with `TIME=slot`, for the history backfill. Export `cloudSlotFor(time: Date, latest: string): string`: the 15-min slot at or before `time`, never after `latest`.

**mapcompose.ts**: export what radarcompose reuses: `text()` (line 400) as `svgText`, the gray helper `g` (line 398) as `gray`, `hhmm` (line 394), plus `quantizeAndHash(data, channels, w, h)`, factored from lines 501–505. Behaviour must not change; the existing mapcompose tests must pass untouched.

**precip.ts (new)**: the pluggable precipitation-type step.

```ts
export interface PrecipTypeSource { name: string; refine(classes: Uint8Array, ctx: { time: Date; grid: GridData | null; fitted: MercBox; w: number; h: number }): Uint8Array }
export const radarSnowColours: PrecipTypeSource; // classes as classifyRadar gave them (RainViewer snow palette), identity
export const gridSnowFallback: PrecipTypeSource; // wraps snowFallback (mapcompose.ts:213) on a copy
export function chain(...s: PrecipTypeSource[]): PrecipTypeSource;
```

The default is `chain(radarSnowColours, gridSnowFallback)`. A future source (for example a national hydrometeor classification) adds one object.

Optional script `check-rainviewer-snow.ts`: fetches the live index and the z7 tiles over `MAP_BBOX` and prints how many pixels `classifyRadar` puts in each class (snow vs rain). This is the live check of the snow option; run it on a snowy day.

**radarhistory.ts (new, pure, clock injected)**: the bounded ring.

```ts
export interface RadarFrame { time: Date; layers: Uint8Array /* per px: class | cloud<<2 */; cloudTime: Date | null; packed: Buffer /* gray4 of the composed replay frame */; still?: Buffer /* 8-bit, newest only */ }
export class RadarHistory {
  constructor(opts: { windowMs: number; maxFrames: number /* 16 */ });
  has(time: Date): boolean;
  put(f: RadarFrame): void;            // sorted by time, same time replaces; prunes time < newest − window; drops the oldest beyond maxFrames
  frames(): readonly RadarFrame[];     // oldest first
  newest(): RadarFrame | undefined;
  strip(): { body: Buffer; gzip: Buffer; hash: string; count: number } | undefined; // undefined with < 2 frames; cached until the next put/replaceAll
  bytes(): number;                     // for the memory bound test and a log line
}
export function packGray4(px: Buffer): Buffer;  // 8-bit n*17 -> nibbles, high first
export function unpackGray4(b: Buffer, n: number): Buffer; // for tests
```

- Pruning is **relative to the newest frame**, not to now. A RainViewer outage therefore does not empty the replay; the widget status shows the staleness.
- The strip hash is the first 16 hex digits of the SHA-256 of `body`. gzip is computed once per strip with `zlib.gzipSync`, level 6.
- Memory: 16 × (558 KB layers + 317 KB packed), plus 634 KB still, is at most about 15 MB. `bytes()` is logged after each put.

**radarcompose.ts (new)**: one frame for the radar page.

```ts
export const RADAR_LEGEND_HEIGHT = 130;
export const RADAR_LEVEL = { clear: 15, cloud: 13, rain: 10, heavy: 6, ink: 0 } as const; // tunable
export interface RadarComposeInput { width; height; fitted: MercBox; classes: Uint8Array | null; clouds: Uint8Array | null;
  windSvg: string; windSummary: string; times: { radar: Date | null; clouds: Date | null; wind: Date | null };
  timeZone; cloudSource; replay?: { index: number; count: number; newest: Date }; title?; cities?; outline? }
export async function composeRadar(input): Promise<{ pixels: Buffer; width; height; hash: string }>;
```

- **Map area**, `height − RADAR_LEGEND_HEIGHT` tall:
  - Base is clear or cloud gray.
  - Rain and heavy rain are **solid fills** (levels 10 and 6), not the map page's hatching, so they do not clash with the black streamlines.
  - Snow keeps the black `*` pattern (`patternInk(SNOW, …)`, `mapcompose.ts:79`) over the base, so it is told apart by texture.
  - Then one SVG on top: wind `<g>`, outline (`loadOutline`), cities (`CITIES`), title. Compose it with sharp as in `composeMap` (lines 493–500), then `quantizeAndHash`.
- **Legend strip**, 130 px:
  - Row 1: swatches Clouds/Rain/Heavy rain/Snow (the same code shape as `composeMap` lines 441–459, with the new fills).
  - Row 2: `windLegendSvg` plus `windSummary`.
  - Row 3: `Radar HH:MM · Clouds HH:MM · Wind HH:MM` and, on the still only, "Tap: last 2 h".
  - Row 4: credits.
- **Replay frames** (`replay` set):
  - Top right: a boxed label with the frame time in bold 30 px ("08:30") and the offset from the newest frame in 20 px ("-1:50", or "now" for the newest).
  - Bottom of the map area: `count` progress dots, the current one filled.
  - No "Tap" hint.
  All of this is server text, so the device does no formatting.
- **Assumption A**: the same `windSvg` (current wind) goes into every frame, so frames differ only in precipitation, clouds and labels.

**Fixtures**: the captured `open-meteo-grid.json` has no wind. Preferred: re-capture it with the new `gridUrl` (one manual run; record the date in README). Fallback: add deterministic synthetic `wind_speed_10m`/`wind_direction_10m` via `make-fixtures.ts`, marked synthetic in README. Update the counts in `mapcompose.test.ts` only if they change (they should not; wind does not affect the map page).

**Tests:**
- mapsources/mapcompose: `gridUrl` contains the wind variables and `wind_speed_unit=ms`; `parseGrid` reads wind and rejects a missing one; `fetchRadarIndex` returns all 4 fixture frames oldest first; `fetchRadarFrame` builds the same URLs as before; `cloudSlotFor` floors to 15 min and is capped at `latest`.
- radarhistory:
  - order and dedupe by time;
  - window pruning relative to the newest frame;
  - the `maxFrames` cap;
  - `bytes()` at most the bound with 16 full frames;
  - `strip()` is undefined below 2 frames, and its hash is stable for the same frames and changes after a `put`;
  - `pack`/`unpack` round-trip, including an odd pixel count;
  - `gunzip(gzip)` equals `body`.
- radarcompose:
  - size, only multiples of 17, the same hash for the same input;
  - the still and the replay frame differ only inside the label box, the dot row and the legend hint area;
  - two replay frames with the same layers and different `index` differ only in label and dots;
  - wind present vs empty `windSvg` changes pixels;
  - rain fill pixels have level 10.

---

## J4. Server: state and HTTP, `server/src/state.ts`, `server/src/server.ts`

Files: `server/src/state.ts`, `server/src/server.ts`, `server/test/state.test.ts`, `server/test/http.test.ts`. Independent of J2 and J3: it works with getter functions.

**state.ts:**
- `FIELD_TYPES` (line 41): `replaySrc: ["map"]`.
- `WIDGET_KEYS` (line 239): insert `"replaySrc"` after `"height"`.
- `MapWidget` (line 147): `replaySrc?: string`.
- `WidgetPatch` (line 179): `replaySrc?: string | null`.
- The patch apply next to `src` (line 365): an empty string or `null` deletes it.

**server.ts:**
- Generalise `handleMapImage` (line 276) to `handleGrayImage(req, res, get: () => MapImage | undefined | "off", notReady: string)`.
- Routes `/api/map.gray` (unchanged behaviour) and `/api/radar.gray`.
- New `handleReplay(req, res)` for `/api/radar/replay.gray`, using `ServerOptions.replay?: () => ReplayStrip | undefined | "off"` with `interface ReplayStrip { body: Buffer; gzip: Buffer; hash: string; count: number; width: number; height: number }`. It sends the headers from J1 and picks gzip when `/\bgzip\b/.test(accept-encoding)`. `HEAD`, `304` (`ifNoneMatchHits`, line 45), `503`/`404`/`405` as in J1.
- Add `ServerOptions.radarImage?`. A missing option means "off", as with `mapImage`.
- The `POST` guard (line 261) already rejects `map`; the radar widget is a `map`.

**Tests:**
- state: key order with `replaySrc`; the field only applies to `map`; `""`/`null` remove it.
- http (`/api/radar.gray`): the same cases as the existing `map.gray` tests (parametrise them).
- http (`/api/radar/replay.gray`):
  - `200` headers (`X-Frame-Count`, `X-Image-*`, `X-Frame-Format: gray4`, `Content-Length` = count × ceil(w·h/2), `Vary`);
  - gzip only with `Accept-Encoding: gzip` (`gunzip` equals the raw body);
  - `304` with the `ETag`; `HEAD` has no body;
  - `503` + `Retry-After` when undefined, `404` when `"off"`, `405` for `POST`.
- `POST /api/tiles/radar` gets `400`.

---

## J5. Server: radar source and wiring

Files:
- new `server/src/radarsource.ts`
- `server/src/weathersource.ts`
- `server/src/config.ts`
- `server/src/index.ts`
- `server/test/radarsource.test.ts` (new), `server/test/weathersource.test.ts`, `server/test/config.test.ts`
- `CLAUDE.md` ("Pages and widgets": radar 60)

Needs J2, J3, J4.

**config.ts** (`loadConfig`, line 134):
- `radarPollSec`: `RADAR_POLL_SEC`, default 60, minimum 30.
- `radarHistoryMin`: `RADAR_HISTORY_MIN`, default 120, range 20–180.
- The radar uses the same `mapWidth`/`mapHeight`/`mapBbox`/`mapClouds` and `weatherSource`. Check `mapHeight ≥ RADAR_LEGEND_HEIGHT + MAP_MIN_AREA_HEIGHT`.
- `PAGE_REFRESH_SEC` already lets `radar` be overridden.

**weathersource.ts:**
- Share the grid:
  - Move the grid `LayerCache` plus `gridTriedAt` and `GRID_MIN_INTERVAL_MS` (lines 43, 204, 211, 265–268) into a small exported `GridFeed` object: `{ cache: LayerCache<GridData>; refresh(): Promise<void> }`, where `refresh` does nothing if the last attempt was under 15 min ago.
  - `startWeather` creates it (or accepts one in `WeatherDeps`) and returns it on `WeatherSource` as `grid`.
  - `refreshMap` calls `grid.refresh()` instead of its own block.
- Factor the status logic of `mapStatus` (lines 222–245) into an exported pure `layersStatus({ layers, hasImage, builtAt, buildFailed, startedAt, now, tz, extraWarning })`, so the map and the radar share it. The map behaviour must not change; the existing `weathersource.test.ts` must stay green.
- `weatherPages` (line 82) returns weather, map and **radar** (`RADAR_PAGE = { id: "radar", title: "Radar", cols: 1, rows: 1, refreshSec: 60 }`).

**radarsource.ts**, `startRadar(store, cfg, deps & { grid: GridFeed }): RadarSource` with `{ stop, image(), replay(), ready, poll() }`.

- **Live mode**, a `setInterval(poll, radarPollSec)` with a busy flag, as in `refreshMap`:
  1. `fetchRadarIndex`. For each index frame within the window that is not yet in the ring, oldest first: `fetchRadarFrame`, then `classifyRadar`, then the default `PrecipTypeSource` chain. At start-up this backfills up to 13 frames × 4 tiles = 53 requests, under 100/min. Spread over two polls if the index has more than 20 frames.
  2. Clouds (`mapClouds === "eumetsat"`): `fetchCloudTime` every poll (6.5 KB). GetMap only for slots not yet cached (`cloudSlotFor` per frame; backfill at most 9 slots). Masks are kept in a `Map<slot, Uint8Array>` pruned with the ring. In grid mode, `gridCloudMask` of the current grid goes into every frame.
  3. `grid.refresh()` (shared, at most every 15 min).
  4. Recompose:
     - a new frame: compose its replay frame and `put` it;
     - a new cloud slot for some frames, or a new grid (wind) time: recompose every ring frame (13 × compose, about 1–3 s of CPU, at most 4 times an hour);
     - always rebuild the still image from the newest frame.
     Streamlines and `windSvg` are computed once per grid time and cached.
  5. Publish: `store.update({ radar: { ...status, src?, replaySrc? } })`. `src` is set only when the still hash changes; `replaySrc = "/api/radar/replay.gray?v=<strip hash>"` only when the strip hash changes, and it is deleted (`""`) below 2 frames. Both are in the same patch, so the device sees one state change.
  6. Status from `layersStatus` with the layers radar, clouds and grid. A failed layer keeps its last good data, as on the map.
- **Fixture mode**: deterministic, no network.
  - Times are the 4 frames of `fixtures/rainviewer-index.json`.
  - The layers are `syntheticLayers` (`mapcompose.ts:305`), with the radar blob shifted by `k × (12, −6)` px for frame k, so the replay visibly moves.
  - The grid and wind come from the fixture grid.
  - All of it is built before `ready` resolves; `index.ts` already awaits `ready` in fixture mode (`index.ts:22`). Await the radar's `ready` too.
- **Off mode**: no page; `image`/`replay` return `"off"`.

**index.ts**: `startRadar(store, config, { log, grid: weather.grid })`; pass `radarImage` and `replay` to `createServer`; `stop()` on shutdown.

**Tests (`radarsource.test.ts`, with an injected fetch that counts URLs and a fake clock, like `weathersource.test.ts`):**
- The first poll fetches the index plus all fixture frames' tiles.
- A second poll with the same index fetches **only** the index and the caps: no tiles, no GetMap.
- A new frame in the index fetches exactly 4 tiles.
- Frames older than the window are not fetched.
- The grid is fetched once across map and radar within 15 min.
- `replaySrc` is absent with 1 frame and present with 2 or more.
- `src` is unchanged when a poll changes nothing.
- A wind change changes both `src` and `replaySrc`.
- Statuses move unknown → ok → warn (radar failing) → error (60 min), as on the map.
- Fixture mode is complete at `ready`, with 4 frames.
- `config.test.ts`: the new variables, their ranges and the height check.
- `weathersource.test.ts`: existing tests pass; one new test that the map page uses the shared grid.

---

## J6. Device: pure C (parse and replay helpers)

Files:
- `device/src/state.h`, `device/src/state.c`
- new `device/src/replay.h`, `device/src/replay.c`
- `device/CMakeLists.txt` (add `${SRC}/replay.c` to `CORE_SOURCES`, line 34)
- `device/tests/test_state.c`, new `device/tests/test_replay.c`

Can run in parallel with J2–J4.

**state.h/state.c:**
- `widget_t` gets `char replay_src[256];` in the map block (`state.h:60`).
- Parse it next to `src` (`state.c:228`) with the same rule: starts with `/` and is shorter than 256, else left empty, never cut.
- `widget_equal` needs nothing (memcmp, calloc rule).

**replay.h/replay.c** (no InkView, no curl):

```c
#define PBM_REPLAY_MAX_FRAMES 24
#define RP_FRAME_SEC 1.0
#define RP_LAST_HOLD_SEC 2.0
#define RP_LOAD_TIMEOUT_SEC 45.0
#define RP_ERR_SHOW_SEC 3.0
typedef struct { char src[256]; int w, h, n; size_t frame_bytes; unsigned char *data; /* n*frame_bytes, gray4 */ } pbm_replay;
void   replay_free(pbm_replay *r);
size_t replay_frame_bytes(int w, int h);                       /* (w*h+1)/2 */
int    replay_check(size_t got, int w, int h, int hdr_w, int hdr_h, int hdr_n, char *err, size_t n); /* like img_check + count 2..MAX */
void   replay_unpack(const pbm_replay *r, int i, unsigned char *dst, int dst_stride); /* frame i -> 8-bit n*17 */
int    replay_diff_bbox(const unsigned char *a, const unsigned char *b, int w, int h, int stride, int *x, int *y, int *bw, int *bh); /* 0 = identical */
typedef enum { RP_IDLE, RP_LOADING, RP_PLAYING, RP_HOLD, RP_ERROR } rp_phase;
typedef enum { RPA_NONE, RPA_DRAW, RPA_FINISH, RPA_TIMEOUT } rp_action;
typedef struct { rp_phase phase; int frame, n; double t0, next_at; } rp_sched;
void      rp_load(rp_sched *s, double now);
void      rp_loaded(rp_sched *s, int n, double now);   /* first frame due now */
void      rp_error(rp_sched *s, double now);
rp_action rp_step(rp_sched *s, double now, int *frame, double *next_in); /* never skips frames: a late tick draws the next one and reschedules from now */
void      rp_stop(rp_sched *s);
```

Also reuse `img_header_dim` (`image.c:31`) for `X-Frame-Count`; it needs no change.

**Tests:**
- test_state: `replaySrc` on a `map` is parsed; it is ignored on a `tile`; a 256-byte value is ignored; a value without the leading `/` is ignored; missing gives `""`; `widget_equal` sees a `replaySrc` change.
- test_replay:
  - unpack: high nibble first, values n×17, odd pixel count, `dst_stride` greater than `w`;
  - `replay_check` messages for a missing, 1, 25 or bad count, size mismatches and length mismatch;
  - `diff_bbox`: identical frames give 0, a single pixel, two corners, a full frame;
  - the scheduler goes LOADING → timeout; LOADING → loaded → DRAW 0..n−1 at 1 s steps → HOLD 2 s → FINISH; a late tick reschedules from now without skipping; `rp_stop` from any phase gives IDLE.
- Run under ASan/UBSan.

---

## J7. Device: network (image worker fetches the strip)

Files:
- `device/src/shared.h`, `device/src/shared.c`
- `device/src/net.c`
- `device/tools/hostcli.c`
- `device/tests/test_shared.c`
- `device/tests/integration.sh`

Needs J6, and J5 for the real-server case.

**shared.h/shared.c**: new fields, documented in the header comment as the others are:
- UI → worker: `rep_want[256]` and `rep_w`, `rep_h`. Set by the UI on a tap; cleared by the UI after it takes the result, and **by `shared_show_page` when the shown page changes**.
- Worker → UI: `rep_pending` (`pbm_replay *`, taken like `img_pending`), `rep_err[128]` (with a seq bump), `rep_busy`.
- `shared_destroy` frees `rep_pending`.

**net.c** (image worker, `img_thread` line 735 / `img_wait_want` line 697):
- The wait loop also wakes for `rep_want[0] && strcmp(rep_want, rep_have) != 0`, and the replay **takes priority** over the still image (the user is waiting).
- `rep_fetch()` is modelled on `img_fetch` (line 590):
  - The cap is `PBM_REPLAY_MAX_FRAMES × replay_frame_bytes(w, h)`; allocate exactly `count × frame_bytes` once the `X-Frame-Count` header is seen, before the body.
  - The header callback parses `X-Frame-Count`/`X-Image-*` with `img_header_dim`.
  - The timeout is 60 s.
  - gzip: at start, `curl_version_info(CURLVERSION_NOW)->features & CURL_VERSION_LIBZ`. If set, use `CURLOPT_ACCEPT_ENCODING "gzip"` (curl decodes, and the length checks apply to the decoded bytes). Otherwise send none. Log which, once.
  - The xferinfo callback aborts (new `AB_CANCEL`) when `sh->stop` is set or `sh->rep_want` no longer equals the src being fetched, which happens when the page was left.
  - A cancel sets no error and no backoff.
- On `R_OK`: hand over `rep_pending`, set `rep_have`, and clear `rep_err`.
- On failure: set `rep_err` with **no retry**, and clear `rep_want` under the lock so the worker does not loop.
- The worker never calls InkView.
- The deep-idle gate: `rep_busy` counts as `img_busy` (`main.c:348`).

**hostcli.c**: a new option `--replay-after N`. After N s, the replay is requested for the shown page's image map that has a `replay_src`, the way the UI does it. It prints `REPLAY src=<src> w=<w> h=<h> frames=<n> bytes=<len> gray4=1` (every nibble in range, decoded), or `REPERR <text>`.

**Tests:**
- test_shared: `shared_show_page` to another page clears `rep_want`; the same page keeps it.
- integration.sh, new case **r)** against the fixture server (`WEATHER_SOURCE=fixture`):
  1. radar page for 8 s with no request: 0 `REPLAY` lines and one `IMAGE` of 734×864 (the still image).
  2. `--replay-after 2`: exactly 1 `REPLAY` with `frames=4`, `bytes=4*317088`.
  3. `--replay-after 2 --switch-after 1 weather` (leave before the request): 0 `REPLAY`.
- A fake-server variant in the style of case i): a wrong `X-Frame-Count` gives a `REPERR` and no second request.
- TSan run of hostcli integration if the script supports it, otherwise the TSan ctest.

---

## J8. Device: UI (tap, playback, drawing)

Files: `device/src/main.c`, `device/src/ui.c`, `device/src/ui.h`, `device/src/widgets.c`, `device/src/widgets.h`. Needs J6 and J7.

**widgets.c:**
- Factor the bitmap creation in `widgets_set_image` (lines 118–143: `NewBitmap8` or built by hand) into `static ibitmap *bitmap8_new(int w, int h)`.
- Add `int widgets_replay_draw(const pbm_replay *r, int i, rect at, int *dx, int *dy, int *dw, int *dh)`. It keeps one replay bitmap and a copy of the previous frame's 8-bit pixels, unpacks frame i (`replay_unpack`), computes the changed bbox (`replay_diff_bbox`; frame 0 is compared with the still image pixels in `img.bm`, or treated as the whole rect), then calls `DrawBitmap(at.x, at.y, bm)`. It returns 0 when nothing changed.
- Add `widgets_replay_end()`, which frees the replay bitmap and copy, and `widgets_touch_image()`, which does `img.gen++` so the next `render(0)` redraws the map rect.
- `widgets_map_same_look` (line 889) also ignores `replay_src`, so a change only there costs no e-ink update.

**ui.c/ui.h:**
- `int ui_image_rect(rect *out)`: the rect of the shown `img_main` map from the last frame pushed (`prev_rects`/`prev_w`, line 32). It returns 0 if none is on screen.
- `void ui_replay_frame(const pbm_replay *r, int i)`: calls `widgets_replay_draw` and then **`PartialUpdate`** over the bbox (no update if nothing changed).
- `void ui_replay_message(const char *msg)`: a white box with a black border and 24 px text, centred low on the image rect, pushed with `PartialUpdate`. The strings are fixed, "Loading replay" or "Replay failed: <err>", and the error text comes from curl or `replay_check`.
- Never `DynamicUpdate` or `PartialUpdateBW`.

**main.c:**
- **Tap**: `EVT_POINTERUP` with `par2 ≥ HEADER_TAP_Y` (handler, line 709):
  - If the replay is not idle: stop it (`rp_stop`, `widgets_replay_end`) and `render(1)`.
  - Otherwise, if the shown page's `state_find_image_on_page` widget has `replay_src[0]` and `ui_image_rect` is valid:
    - If the cached `pbm_replay` has that src: `rp_loaded` at once.
    - Otherwise: set `sh.rep_want`/`rep_w`/`rep_h` under the lock and broadcast, `rp_load`, and `ui_replay_message("Loading replay")`.
    - Then `go_fast`, and arm the timer `SetWeakTimer("pbm_replay", replay_timer, 100)`.
- **replay_timer**:
  - Take `rep_pending`/`rep_err` under the lock; on a result, clear `rep_want`. The tick may also take them (same lock pattern as `img_pending`, `main.c:419`), and hand them to the same handler.
  - Run `rp_step`:
    - `RPA_DRAW`: `ui_replay_frame`.
    - `RPA_FINISH`: `widgets_replay_end`, `widgets_touch_image`, `render(1)` (FullUpdate back to the still).
    - `RPA_TIMEOUT` or an error: show the message for `RP_ERR_SHOW_SEC`, then `widgets_touch_image` and `render(0)`.
  - Re-arm with `next_in`.
  - Keep the last `pbm_replay` cached (one, replaced on a new download), so a second tap with the same `replaySrc` plays without a download.
- **No render during a replay**: `render()` (line 106) returns early while `rp.phase` is not `RP_IDLE`/`RP_ERROR` and sets `render_deferred = 1`. States are still taken by `tick()`. The finish does `render(1)`, which covers anything deferred.
- **Page keys** (`page_turn`, line 183): stop the replay first. The page change is a FullUpdate anyway, and `shared_show_page` clears `rep_want`, which cancels the download.
- `EVT_SHOW`/`EVT_FOREGROUND`/menu open: stop the replay, then the existing `render(1)`.
- **Deep idle** (`deep_try`, line 330): `d.ui_busy |= rp.phase != RP_IDLE` and `d.img_busy |= sh.rep_busy`.
- **Logging (INFO)**: replay start (cached or download), download size, time and gzip yes/no, each frame's bbox and the time its PartialUpdate took (measured around the call), and the total. This is the data to tune with on the device.

Tests: the logic is in J6's `rp_*` (host tested). Here: `./build.sh device` with no warnings, and the host ctest suite still green. On-device checks are in J10.

---

## J9 (optional, early). Device spike: gray partial update speed

Files: `device/spike/spike.c` only, as a new experiment, "E5 replay timing". It needs the user, the device and Docker.

- Draw 13 synthetic 734×864 frames at the map rect: a moving gray blob, lines, a time-label box. Push each with `PartialUpdate` over (a) the full rect and (b) the diff bbox, at 1 s intervals. Log the duration of each call (`CLOCK_MONOTONIC`), then do a FullUpdate.
- The user photographs or screenshots the ghosting after frame 13.
- Result: confirms that 1 frame per second is feasible and whether intermediate full refreshes are needed. If not, J8 changes only `RP_FRAME_SEC` or adds a mid-replay FullUpdate.

---

## J10. Acceptance and docs

Needs everything above. It needs the user, the device and Docker.

- Run the full done-check set.
- Live server for 30 min: log that tiles are fetched only on new frames (about every 10 min), the grid at most every 15 min, the ring size and `bytes()`, and that `src`/`replaySrc` change about every 10 min.
- On the device:
  - The radar page polls every 60 s (`POLL 1m` in the header).
  - A tap plays 13 frames with time labels; the log shows per-frame PartialUpdate durations; the run ends with a full refresh.
  - A second tap plays without a download.
  - Leaving the page mid-download cancels it (log).
  - Screenshots via BMP → `sips -s format png`.
  - Check that the wind lines are readable over rain fills, and tune `WIND.dSep`, `WIND_CLASSES` and `RADAR_LEVEL` if not.
- Update CLAUDE.md: radar 60 in the page list, the replay in the device facts once measured, and the server endpoints.

---

## Risks

- **Gray partial-update speed and ghosting** (not confirmed on hardware): 734×864 gray partials may take more than 0.5 s, and 13 of them may ghost. Mitigations: diff bboxes, the final FullUpdate, and J9 measuring early.
- **Wind lines over precipitation** could look cluttered. Mitigations: solid precipitation fills on this page, the white casing, and `dSep`/classes in one constant. Tune from photos taken on the device.
- **Server CPU** to recompose 13 frames on every wind or cloud change: a few seconds, at most 4 times an hour. Cache the streamlines per grid time.
- **RainViewer snow** on the free tier is unverified: the pluggable `PrecipTypeSource` with the grid fallback default, plus the check script.
- **Images on the device**: there is still one still image at a time, so switching between the map and radar pages downloads 634 KB each time. Acceptable now; a 2-slot cache is a possible later change.
- **Download size without gzip**: 4.1 MB over LAN, about 2–4 s (not measured). It happens only on a tap, and the radio is already on (about 135 mA) on a 60 s page.
- **libcurl and zlib on the device**: not confirmed from the code. It is checked at runtime with `CURL_VERSION_LIBZ` and falls back to uncompressed.
- **Grid re-capture**: the captured Open-Meteo fixture has no wind. Re-capture it (needs network) or synthesise the wind (J3).

## Not confirmed from the code / open questions

1. Whether InkView's `PartialUpdate` uses a gray waveform and how fast it is on a 734×864 rect (also open in plan-v2 §791–823). J9 answers this.
2. Whether the libcurl in the sysroot is built with zlib.
3. **Region**: the research report talks about Finland (MET Nordic, FMI, 60°N), but the repo default `MAP_BBOX` is Podkarpackie, Poland. The plan does not depend on the region (it uses `MAP_BBOX`). Confirm the target region; for Finland, check cloud-mask quality at 60°N and consider the FMI precipitation-type source as a `PrecipTypeSource`.
4. Whether RainViewer's `_1` snow colours appear on the free tier. Run the check script on a snowy day.
5. Product choices, kept with defaults:
   - keep the old `map` page next to `radar` (default: keep);
   - decision A (current wind in every replay frame) and km/h (user);
   - the palette in `RADAR_LEVEL`;
   - no automatic replay retry.

## User decisions (2026-12-04, override anything above)
- Wind unit km/h. The old map page stays alongside the radar page. Radar area = map area (Podkarpackie).
- J9 (device spike) is dropped. Replay timing is controlled from the server instead: optional widget fields `replayFrameMs` (default 1000) and `replayHoldMs` (default 2000), set from env `RADAR_REPLAY_FRAME_MS` / `RADAR_REPLAY_HOLD_MS` (J4/J5), parsed and clamped on the device (J6) and used by playback (J8). See docs/protocol.md for the final names.
- Polling changed by the user: the server checks the radar/cloud sources every 300 s (`RADAR_POLL_SEC` default 300, min 30), and the radar page has `refreshSec` 300 (not 60).
