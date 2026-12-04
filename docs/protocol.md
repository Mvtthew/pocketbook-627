# Dashboard protocol (server <-> PocketBook PB627)

This is the contract between the dashboard server (`server/`) and the
PocketBook PB627 e-ink app (`device/`). The server publishes pages of
widgets (tiles and charts); the device renders them. The device either **polls** `GET /api/state`
at a configurable interval or keeps **one SSE connection** open to
`GET /api/events`.

All bodies are UTF-8 JSON that contains **only ASCII characters**: any
non-ASCII text is sent as a JSON `\uXXXX` escape. Times are ISO 8601 in UTC
with milliseconds, e.g. `2026-12-04T05:12:51.437Z`.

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
| `widgets` | array | Widgets in display order. May be empty. A device stores 32 per page and shows at most `cols`×`rows` (at most 24); the rest are counted in the footer's "+N more". |

### Common widget fields

| Field | Type | Notes |
|---|---|---|
| `type` | string | `tile`, `line`, `bar` or `donut`. Missing = `tile`. See *Widget types*. |
| `id` | string | Same pattern as page ids, unique across **all** pages. A widget without an id is skipped. |
| `title` | string | Label to show. |
| `w`, `h` | integer, optional | Size in grid cells. Missing, below 1 or not a number = 1. Fractions are truncated. Cut to the page grid. |
| `description` | string, optional | Muted one-line text under the title. Skipped in cells shorter than 150 px. **Omitted** when empty. |
| `status` | string | One of `ok`, `warn`, `error`, `unknown`. Devices must treat any other value as `unknown`. |
| `detail` | string, optional | Short bottom line. **Omitted** when empty. |
| `updatedAt` | string | Last time this widget's content changed. |

The server writes widget keys in this order, leaving out absent ones: `type`,
`id`, `title`, `w`, `h`, `value`, `unit`, `description`, `series`, `labels`,
`segments`, `min`, `max`, `legend`, `status`, `detail`, `updatedAt`. Devices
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

The demo server keeps at most 8 pages and 32 widgets per page and cuts
series, points, bars and segments to these limits (and `w` to 1–4, `h` to
1–6, `shade` to 0–15). It logs a warning when the state document is over
256 KiB. It does not cut strings: `POST` accepts up to 200 characters per
string (see below), and the device cuts them to the lengths above.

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
and an ETag or `Last-Event-ID` the device kept from before a restart does not
match a new, different state by chance. The value fits in a signed 32-bit
integer until 2038; devices should store it as a 64-bit integer or as a string.

Devices only ever compare versions for **equality**.

## `GET /api/state`

Returns `200` with the full state as `application/json; charset=utf-8`,
`Cache-Control: no-cache` and an `ETag` header equal to the version in double
quotes: `ETag: "1796361172"`.

Conditional requests: send the last ETag back as `If-None-Match`. If the
version is unchanged the server answers `304 Not Modified` with no body (and
the same `ETag`). Weak tags (`W/"..."`) and `*` are accepted too.

Polling loop:

1. `GET /api/state` with `If-None-Match: <last etag>` (omit on first request).
2. `200`: render the body, store the new `ETag`. `304`: nothing to do.
3. Wait the poll interval and repeat. On network error, keep the old screen,
   mark it stale if wanted, and retry at the next interval.

`HEAD /api/state` is supported as well.

## `GET /api/events` (Server-Sent Events)

Response headers: `Content-Type: text/event-stream; charset=utf-8`,
`Cache-Control: no-cache, no-transform`, `X-Accel-Buffering: no`. The body is
never compressed and each message is flushed as soon as it is written.
Lines end with `\n`; messages end with an empty line.

On connect the server sends, in this order:

```
retry: 5000

id: 1796361173
event: state
data: {"version":1796361173,...full state on one line...}

```

- `retry: 5000` — reconnect delay in ms; sent first, in its own block.
- The `state` message: `id` is the version, `data` is the same JSON as
  `GET /api/state` on a single line.
- If the request carries a `Last-Event-ID` header equal to the current
  version, the initial `state` message is **skipped** (the device already has
  that state). Any other value, or none, gets the state immediately.

After that the server sends:

- a `state` message (same format) on every change;
- a comment `: ping` every 15 s (server setting `PING_SEC`), on a fixed
  timer, whether or not state messages were sent in between.

Device rules:

- Treat the connection as dead if nothing (state or ping) arrives for about
  2.5 times the ping interval (about 40 s with the default), close it and
  reconnect.
- Reconnect after `retry` ms, sending `Last-Event-ID: <last id seen>`.
- Lines starting with `:` are comments and must be ignored. Unknown event
  types and fields must be ignored.
- Each `state` message holds the full state; there are no partial updates.

## `GET /api/health`

`200` with `{"ok":true}`.

## `POST /api/tiles/:id` (testing only)

Sets one widget by hand. Body: a JSON object with any of these fields:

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
- a new widget on a page that already has 32 widgets.

The demo generator overwrites its own widgets on its next tick: on page
`overview` the tiles `cpu`, `ram`, `disk`, `uptime`, `build`, `clock`; on
page `trends` the charts `cpu_hist` (line), `disk_use` (donut), `requests`
(bar) and `ram_hist` (line). Widgets with other ids stay as set.

## Errors

Unknown paths: `404 {"error":"not found"}`. Wrong method: `405` with an
`Allow` header.
