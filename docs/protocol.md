# Dashboard protocol (server <-> PocketBook PB627)

This is the contract between the dashboard server (`server/`) and the
PocketBook PB627 e-ink app (`device/`). The server publishes pages of
widgets (tiles, charts, weather and map images); the device renders them. The device
**polls** `GET /api/state?page=<id>` for the page it shows, at that page's
period (`refreshSec`); see *Polling* under `GET /api/state`. There is no push
channel: the device only polls.

All bodies are UTF-8 JSON that contains **only ASCII characters**: any
non-ASCII text is sent as a JSON `\uXXXX` escape. Times are ISO 8601 in UTC
with milliseconds, e.g. `2026-12-04T05:12:51.437Z`.

The one exception is the image of a `map` widget (`GET /api/map.gray`), which is raw binary.

## Data model (protocol v2)

```json
{
  "version": 1796361172,
  "updatedAt": "2026-12-04T05:12:51.437Z",
  "title": "Demo dashboard",
  "pages": [
    {"id": "trends", "title": "Trends", "cols": 2, "widgets": [
      {"type": "tile", "id": "cpu", "title": "CPU", "value": "37", "unit": "%",
       "description": "all cores, 5 s average", "status": "ok", "updatedAt": "2026-12-04T05:12:51.437Z"},
      {"type": "donut", "id": "disk_use", "title": "Disk", "value": "52", "unit": "%",
       "segments": [{"label": "used", "value": 52}, {"label": "free", "value": 48}],
       "legend": true, "status": "ok", "updatedAt": "2026-12-04T05:12:51.437Z"},
      {"type": "line", "id": "cpu_hist", "title": "CPU and RAM", "w": 2, "value": "37", "unit": "%",
       "description": "last 60 samples", "min": 0, "max": 100,
       "series": [{"label": "CPU", "values": [12, 30, 41, 37]},
                  {"label": "RAM", "values": [38, 39, 41, 40]}],
       "legend": true, "status": "ok", "updatedAt": "2026-12-04T05:12:51.437Z"},
      {"type": "bar", "id": "requests", "title": "Requests", "w": 2, "h": 1,
       "labels": ["-3", "-2", "-1", "now"], "min": 0,
       "series": [{"label": "ok", "values": [120, 98, 143, 131], "shade": 10},
                  {"label": "errors", "values": [3, 0, 7, 2], "shade": 0}],
       "legend": true, "status": "warn", "detail": "7 errors peak", "updatedAt": "2026-12-04T05:12:51.437Z"}
    ]}
  ]
}
```

### Document

| Field | Type | Notes |
|---|---|---|
| `version` | integer | Goes up by exactly 1 on every change of the state. Never goes down while the server runs. See *Version numbers* below. |
| `updatedAt` | string | Time of the last change of any widget. |
| `title` | string | Dashboard title. |
| `pages` | array | Pages in display order. A device stores at most 8 pages. |

The server sends only `pages`; it no longer sends the v1 `tiles` array (see
*v1 (`tiles`)* below).

### Page fields

| Field | Type | Notes |
|---|---|---|
| `id` | string | `[A-Za-z0-9_-]{1,64}`, stable. The device keeps the current page by this id across updates. A page without an id is skipped. |
| `title` | string | May be empty; the header then shows the dashboard `title`. |
| `cols` | integer, optional | Grid columns, 1–4. Missing or 0 = auto: 2, or 3 when the page has more than 12 widgets. Values above 4 count as 4. |
| `rows` | integer, optional | Grid rows, 1–6. Missing or 0 = auto: the rows the widgets use, at least 3, at most 6. Values above 6 count as 6. |
| `refreshSec` | integer, optional | How often the device polls while this page is shown, in seconds, 10–86400. Missing, 0, negative or not a number = no hint: the device uses its default (see *Polling*). The demo server sends overview 60, trends 300, weather 900, map 900; `PAGE_REFRESH_SEC` overrides them. |
| `widgets` | array | Widgets in display order. May be empty. A device stores 32 per page and shows at most `cols`×`rows` (at most 24); the rest are counted in the footer's "+N more". |

### Common widget fields

| Field | Type | Notes |
|---|---|---|
| `type` | string | `tile`, `line`, `bar`, `donut`, `weather` or `map`. Missing = `tile`. See *Widget types*. |
| `id` | string | Same pattern as page ids, unique across **all** pages. A widget without an id is skipped. |
| `title` | string | Label to show. |
| `w`, `h` | integer, optional | Size in grid cells. Missing, below 1 or not a number = 1. Fractions are truncated. Cut to the page grid. |
| `description` | string, optional | Muted one-line text under the title. Skipped in cells shorter than 150 px. **Omitted** when empty. |
| `status` | string | One of `ok`, `warn`, `error`, `unknown`. Devices must treat any other value as `unknown`. |
| `detail` | string, optional | Short bottom line. **Omitted** when empty. |
| `updatedAt` | string | Last time this widget's content changed. |

The server writes widget keys in this order, leaving out absent ones: `type`, `id`, `title`, `w`, `h`, `value`, `unit`, `description`, `series`, `labels`, `segments`, `min`, `max`, `legend`, `icon`, `night`, `condition`, `facts`, `marks`, `now`, `src`, `width`, `height`, `status`, `detail`, `updatedAt`. Devices
must not rely on the order.

Devices must ignore fields they do not know, so the server can add fields
without breaking them.

## Layout

- **The grid.** Each page is a grid of `cols` columns and `rows` rows (auto
  rules in the page table above). With 2 columns and 3 rows a cell is
  361×280 px, the size of a v1 tile.
- **Widget size.** `w` × `h` cells, cut to the grid.
- **Placement.** Widgets are placed in order. Each goes to the first free spot
  where it fits, scanning left to right and top to bottom, starting at the
  previous widget's spot. The flow never moves backwards, so a hole can stay
  (for example a 2-wide widget after a lone 1-wide one) and reading order is
  kept.
- **Overflow.** The first widget that does not fit, and every widget after it,
  is not drawn; the footer says "+N more".
- **Pages.** The device's left/right buttons switch pages and wrap round. The
  header shows the page title, the page number ("2/3") and the battery.

## Widget types

### `tile`

| Field | Type | Notes |
|---|---|---|
| `value` | string | Main value, already formatted. The device shows it as is and does no number formatting. |
| `unit` | string, optional | Shown next to the value. **Omitted** when there is none. |

### `line`

| Field | Type | Notes |
|---|---|---|
| `series` | array | Up to 3 objects `{label?, values: number[], shade?}`, oldest value first. The device keeps the **last** 120 numeric values of each series and skips non-numbers. Later series are ignored. |
| `min`, `max` | number, optional | Y range. Default: the range of the data. |
| `value`, `unit` | string, optional | Headline, shown in the title row. |
| `legend` | boolean, optional | Default `false`. |

Series 0, 1 and 2 also differ in line style: thick, thin, dashed.

### `bar`

As `line`, but:

- the device keeps the **first** 24 values of each series (category order);
- `labels`: optional array of strings, one per category; the first 24 are
  kept, a non-string counts as `""`;
- bars of the same category are grouped side by side and grow from 0;
  `min`/`max` default to the data range including 0.

### `donut`

| Field | Type | Notes |
|---|---|---|
| `segments` | array | Up to 6 objects `{label, value: number >= 0, shade?}`, drawn clockwise from 12 o'clock as shares of the sum. A negative or non-number value counts as 0. |
| `value`, `unit` | string, optional | Drawn in the centre. |
| `legend` | boolean, optional | Default `false`. |

### `weather`

Current weather for one place, with an hourly temperature chart. Meant to
fill a page (`cols` 1, `rows` 1).

| Field | Type | Notes |
|---|---|---|
| `title` | string | The place, e.g. `"Rzeszów, Podkarpackie"` (non-ASCII as `\u` escapes, like all text). |
| `value` | string | Current temperature, already formatted, e.g. `"-2.4"`. Empty: the device shows `--`. |
| `unit` | string, optional | e.g. `"°C"`. |
| `icon` | string, optional | One of `clear`, `partly`, `cloudy`, `fog`, `drizzle`, `rain`, `sleet`, `snow`, `thunder`. The device draws it from lines and fills. Any other value, or missing: no icon. |
| `night` | boolean, optional | Default `false`. With `clear` and `partly` the device draws a moon instead of the sun. |
| `condition` | string, optional | Short text under the temperature, e.g. `"Light snow"`. |
| `facts` | array, optional | Up to 6 objects `{label: string, value: string}`, e.g. `{"label": "Snow depth", "value": "12 cm"}`, shown in order as label/value rows. Values are formatted by the server. A non-object, or an entry with an empty or missing label, is skipped. |
| `series` | array | The temperature chart. Only the **first** series is used: its first 24 numeric values, oldest first, one per point. Its `label` and `shade` are not used. |
| `labels` | array of strings, optional | One x-axis label per point (e.g. hours `"10"` ... `"18"`), as for `bar`: the first 24 are kept, a non-string counts as `""`. |
| `marks` | array of strings, optional | One short text per point, drawn next to it (e.g. `"-3°"`). The first 24 are kept; a non-string counts as `""`, and `""` draws nothing. |
| `now` | integer, optional | Index of the point that is "now". Points before it are the past, drawn as a solid line over a light gray band. Points after it are the forecast, drawn dashed. A vertical marker goes through the `now` point. Missing, negative or not below the number of points: no marker, and the whole line is solid. |
| `min`, `max` | number, optional | Y range, as for `line`. Default: the range of the data. |

Layout on the device:
- the title row and badge, and `description` if given, as on every widget;
- the icon on the left, and `value` with `unit` in large type on the right, with `condition` under it;
- the `facts` rows;
- the chart at the bottom;
- `detail` (the demo server puts the data time and the source credit there) on the last line.

The demo server's `weather` widget has 9 hourly points, from 4 hours ago to 4 hours ahead, with `now` = 4.

### `map`

A grayscale picture rendered by the server and downloaded separately by the
device. Meant to fill a page (`cols` 1, `rows` 1).

| Field | Type | Notes |
|---|---|---|
| `src` | string | Path of the image on the same server, starting with `/`, e.g. `"/api/map.gray?v=3f9a1c2b7d004e11"`. ASCII, at most 255 bytes. A longer `src`, or one that does not start with `/`, counts as missing. It changes when the pixels change, and only then. Missing or empty: there is no image yet. |
| `width`, `height` | integer | Image size in pixels. The image body is exactly `width` × `height` bytes (see `GET /api/map.gray`). Each 1-1024, and `width` × `height` at most 786432. |

- **Downloads.** The device downloads `<server_url><src>` when `src` changes, and only then, and only **while the map page is shown** (see *One image*). A changed `version` with the same `src` does not download the image again. While the new image downloads, the device keeps drawing the image it has, if the size is the same.
- **Drawing.** The device draws the image with its top-left corner at the widget's top-left corner, cut to the widget rectangle. Any part of the rectangle the image does not cover is white. Over a shown image it draws no frame, title or shadow: the image carries its own title, legend, data time and attribution. When `status` is not `ok`, it draws the status badge (as on other widgets) in the top-right corner of the image.
- **No image.** Before the first image has downloaded, or when there is none, the device draws the normal frame and `title` with a short message in the body: "loading map", or the download error.
- **Size.** On the PB627 a single widget on a page with `cols` 1, `rows` 1 is 734 × 864 px: 758 − 2×12 wide, and 1024 − 100 (header) − 36 (footer) − 2×12 high. The demo server renders to exactly that size.
- **One image, shown page only.** The device downloads only one image: that of the first `map` widget **on the shown page**, in widget order, that has a valid `src` and size. Other `map` widgets are drawn as in the *No image* case. While no page with a map is shown, nothing is downloaded, even if `src` changes. On a switch to the map page, the device downloads at once if `src` differs from the image it holds; until then it draws the image it has, but only on the widget it was downloaded for (same page and widget `id`) or on a map with the same `src`. A map on another page shows *loading map* until its own image arrives. Leaving the map page keeps the image in memory, and a download error and its retry delay too.
- **Grays.** The server sends only the 16 grays `n` × 17 (n = 0-15); the device draws every byte as it is.

### Grays, legend and numbers

- `shade`: integer 0–15, gray `shade × 0x111111` (0 = black, 15 = white).
  Missing = a palette by the series or segment index:
  `0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888`.
- Chart plot areas are always white whatever the status; the status shows in
  the border, title and badge.
- Legend entries are the series or segment labels in order, each with its
  swatch. Empty labels are left out.
- Charts draw no axis numbers and legends show labels only: the device does
  no number formatting. Put text like "used 52%" into a label, or the range
  into `description`.

### Unknown types

A widget of any other `type` is drawn as a placeholder: its frame and title
with "unsupported: <type>". Names kept for later: `number`, `text`, `gauge`,
`table`.

### Device limits

| Limit | Value |
|---|---|
| Pages | 8 |
| Widgets stored per page | 32 (more are counted in "+N more") |
| Widgets shown per page | `cols`×`rows`, at most 24 |
| Series per line/bar | 3 |
| Points per line series | 120 (the last ones) |
| Bars per series, labels | 24 (the first ones) |
| Donut segments | 6 |
| State document | 256 KiB (262144 bytes); a larger document is rejected as a whole and the screen keeps the last state |
| Weather facts | 6 |
| Weather points, `labels`, `marks` | 24 (the first ones); only the first series |
| Map images | 1 at a time (the first `map` widget with a valid `src` on the shown page) |
| Map image size | `width`, `height` 1-1024, `width` × `height` <= 786432 bytes (768 KiB); a wrong-sized or larger image is not drawn |

Strings are kept up to a number of bytes (UTF-8, after `\u` escapes are
decoded); longer ones are cut at a UTF-8 character boundary:

| String | Bytes kept |
|---|---|
| widget and page `id` | 64 |
| `type` | 23 |
| `title` (root, page, widget), `value` | 127 |
| `unit` | 31 |
| `description`, `detail` | 255 |
| `updatedAt` | 31 |
| series and segment `label` | 31 |
| bar `labels` | 15 |
| weather `icon` | 15 |
| weather `condition` | 63 |
| fact `label`, fact `value` | 31 |
| weather `marks` | 15 |
| map `src` | 255 (a longer one is ignored, not cut) |

The demo server keeps at most 8 pages and 32 widgets per page and cuts
series, points, bars and segments to these limits (and `w` to 1–4, `h` to
1–6, `shade` to 0–15). It logs a warning when the state document is over
256 KiB. It does not cut strings: `POST` accepts up to 200 characters per
string (see below), and the device cuts them to the lengths above. For `weather` widgets it keeps one series of the first 24 values, the first 24 `labels` and `marks`, and the first 6 `facts`.

## Weather and map pages (demo server)

Unless the server runs with `WEATHER_SOURCE=off`, it adds two pages after
the demo pages:

- `weather` (title "Weather", `cols` 1, `rows` 1) with the widget `weather`
  (type `weather`), refreshed from Open-Meteo every `WEATHER_REFRESH_SEC`
  (default 600 s) for `WEATHER_LAT`/`WEATHER_LON` (default 50.04 / 22.00),
  titled `WEATHER_LABEL` (default "Rzeszów, Podkarpackie").
- `map` (title "Weather map", `cols` 1, `rows` 1) with the widget `map`
  (type `map`): Podkarpackie with clouds, rain and snow, the voivodeship
  outline and city names, rebuilt every `MAP_REFRESH_SEC` (default 600 s).

Status of both widgets:

- `unknown`: no data yet.
- `ok`: the last refresh worked.
- `warn`: a refresh failed and older data is shown; `detail` says since when.
- `error`: no good data for 60 minutes.

On the map, each layer keeps its last good data when its source fails, and
the image shows each layer's own time.

Credits: `detail` of `weather` names Open-Meteo.com (CC BY 4.0). The map image
credits RainViewer, EUMETSAT, Open-Meteo.com, and GUGiK data via polska-geojson
(MIT).

`WEATHER_SOURCE=fixture` (used by the tests) serves fixed data and a fixed
image with no outbound requests. Both widgets are complete before the server
starts listening, and they do not change afterwards.

## v1 (`tiles`)

Protocol v1 had a root `tiles` array (objects with `id`, `title`, `value`,
`unit`, `status`, `detail`, `updatedAt`) and no `pages`. Devices still accept
such a document and show it as one page (`id` `main`, empty title, auto
grid) of 1×1 tiles; auto columns give the v1 look (6 tiles → 2 columns × 3 rows at
361×280 px). The server no longer sends `tiles`, so a v1 device binary
shows an error against the v2 server: update both together.

## Version numbers

The first version after the server starts is the Unix time in seconds at
start-up (e.g. `1796361172`), not 0 or 1. The server changes at most a few
times per second on average, so versions stay increasing across restarts
and an ETag the device kept from before a restart does not
match a new, different state by chance. The value fits in a signed 32-bit
integer until 2038; devices should store it as a 64-bit integer or as a string.

Devices only ever compare versions for **equality**.

## `GET /api/state`

Returns `200` with the full state as `application/json; charset=utf-8`,
`Cache-Control: no-cache` and an `ETag` header. `HEAD /api/state` is
supported as well (same headers, no body). The query string is optional.

**`?page=<id>` (per-page ETag).** With the id of a known page, the body is
still the **full document** (all pages), but the ETag is that page's tag:

```
ETag: "weather.1796361180"
```

The number is the `version` at the last change of that page's widgets, or at
the last change of the page list (a page added), whichever is later. So the
tag stays the same while only other pages change. Devices treat the tag as
an opaque string and only compare it for equality.

**No `page`, an empty or an unknown `page`:** the ETag is the global version in
double quotes, `ETag: "1796361172"`, which changes on every change of the
state. (An unknown page gets the full document, so a device whose page was
removed sees the new page list and moves to another page.)

Conditional requests: send the last ETag you got **for the same query** back
as `If-None-Match`. If it is still current the server answers `304 Not
Modified` with no body (and the same `ETag`). Weak tags (`W/"..."`) and `*`
are accepted too. A page tag never matches the global tag or another page's
tag, so mixing them up only costs a `200`, never a wrong `304`.

### Polling

The device polls only the page it shows:

1. `GET /api/state?page=<shown id>` with `If-None-Match: <last ETag for that
   page>` (omit it when there is none for that page).
2. `200`: take the body (all pages are now current) and store the `ETag`
   for that page. `304`: nothing changed on that page; nothing to redraw.
3. Wait that page's period and repeat. On a network error keep the old
   screen, retry with backoff, and mark it stale if wanted.

**Period of a page:** its `refreshSec`, or the device default when it has
none (a v1 document never has one). The device default is 300 s
(`poll_interval_sec`), and the period is never below a device floor of 30 s
(`refresh_min_sec`) nor above 86400 s, whatever the server sends.

**Page switch:** when the user moves to another page, the device draws it at
once from the data it has. If that page's last successful fetch (200 or 304)
is at least one period old, it fetches right away; otherwise it waits for the
rest of the period. When the fetch brings a change, the device redraws.

**Header time:** the "Updated" time in the header is when the **shown page**
last changed (the last `200` that changed it), not the time of the last
check. A `304`, or a `200` that changes only other pages, does not change it,
so it costs no e-ink update.

Pages that are not shown are not polled; their data is as current as the
last `200` for any page.

## `GET /api/health`

`200` with `{"ok":true}`.

## `GET /api/map.gray`

The current image of the `map` widget. The query (`?v=...`) is ignored by
the server; it only makes the URL change with the image. The answer is
always the **current** image, which can be newer than the `src` the device
saw. The device then gets the newer state shortly after and downloads once
more.

`200`: the body is exactly `width` × `height` bytes of 8-bit gray. One byte
per pixel, rows from top to bottom, each row from left to right. There is no
header and no row padding. 0 = black, 255 = white. The server uses only
multiples of 17 (16 levels). Headers:

- `Content-Type: application/octet-stream`
- `Content-Length: <width × height>`
- `ETag: "<hash>"`: the same 16 lowercase hex digits as `v` in the current `src` (start of the SHA-256 of the pixels)
- `X-Image-Width: <width>`, `X-Image-Height: <height>`: the same as in the state
- `Cache-Control: no-cache`
- never compressed (no `Content-Encoding`)

Other answers:

- `If-None-Match` with the current ETag (weak tags and `*` too): `304`, no body, same `ETag`.
- `HEAD`: the same headers, no body.
- `503 {"error":"map not ready"}` with `Retry-After: 30` before the first image is built.
- `404 {"error":"not found"}` when the server runs without the map (`WEATHER_SOURCE=off`).
- Other methods: `405` with `Allow: GET, HEAD`.

Device rules:

- Accept only a `200` with exactly `width` × `height` bytes and, when they are sent, `X-Image-Width`/`X-Image-Height` equal to the widget's `width`/`height`. Anything else is an error: keep what is on the screen and show the error only while there is no image.
- After an error, retry after 5 s, doubling up to 60 s, while `src` stays the same; try at once when `src` changes.
- The download runs beside the state polling, on its own connection, and only while the map page is shown.

## `POST /api/tiles/:id` (testing only)

Sets one widget by hand.

**Auth.** When the server has a token configured (`API_TOKEN`), the request
must carry `Authorization: Bearer <token>`. A missing header, another scheme
or a wrong token gets `401 {"error":"unauthorized"}` with
`WWW-Authenticate: Bearer realm="pbmonitor"`, before the body is read; nothing
changes. Without a token POST is open (the server logs a warning at start).
The GET endpoints (`/api/state`, `/api/health`,
`/api/map.gray`) never need a token, so the device sends none.

Body: a JSON object with any of these fields:

| Field | Accepted | Notes |
|---|---|---|
| `title`, `value`, `unit`, `description`, `detail` | string | Numbers and booleans are turned into strings. An empty string or `null` removes `unit`, `description`, `detail` (and a chart's `value`). At most 200 characters (the device keeps fewer bytes: see *Device limits*). |
| `status` | `ok`, `warn`, `error`, `unknown` | |
| `type` | `tile`, `line`, `bar`, `donut` | Only used when the widget is created (default `tile`). |
| `page` | page id | Only used when the widget is created (default: the first page). An unknown page is created with its id as title, after the existing pages. |
| `w`, `h` | integer >= 1, or `null` | Cut to 1–4 / 1–6. `null` removes it. |
| `series` | array of `{label?: string, values: number[], shade?: number}` | `line`, `bar` only. Replaces all series. Cut to the device limits. |
| `labels` | array of strings | `bar` only. Bar category labels. |
| `segments` | array of `{label?: string, value: number, shade?: number}` | `donut` only. Replaces all segments. A missing label is `""`; negative values become 0. |
| `min`, `max` | number, or `null` | `line`, `bar` only. `null` removes it. |
| `legend` | boolean | `line`, `bar`, `donut` only. |

The server cuts data to the *Device limits* above and `shade` to 0–15.
Unknown ids create a new widget (title defaults to the id) and answer `201`;
existing widgets answer `200`. The body of the answer is
`{"version": <new version>, "tile": {...the widget...}}`. Bad input gets
`400` with `{"error": "..."}`; bodies over 16 KiB get `413`. Also `400`,
with nothing changed:

- a field for another widget type, e.g. `series` for a tile. An existing
  widget keeps its type; a new one has `type` (default `tile`);
- a new widget on a new page when there are already 8 pages;
- a new widget on a page that already has 32 widgets;
- a widget of type `weather` or `map` (they are written by the server's weather source).

The demo generator overwrites its own widgets on its next tick: on page
`overview` the tiles `cpu`, `ram`, `disk`, `uptime`, `build`, `clock`; on
page `trends` the charts `cpu_hist` (line), `disk_use` (donut), `requests`
(bar) and `ram_hist` (line). Widgets with other ids stay as set. The weather source overwrites `weather` and `map` on every refresh.

## Errors

Unknown paths: `404 {"error":"not found"}`. Wrong method: `405` with an
`Allow` header. POST without a valid token (when one is configured): `401`.
