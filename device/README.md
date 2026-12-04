# pbmonitor (device app)

Native C InkView dashboard for the PocketBook Touch Lux 4 (PB627, firmware U627.6.5.x).
Design and contracts: `../docs/device-plan.md`; protocol: `../docs/protocol.md`.

## Build

Requirements: Docker (Docker Desktop on macOS). Host tests also need `cmake` and libcurl
(`brew install cmake`; macOS ships libcurl).

```sh
./build.sh spike    # dist/pbspike.app    (ARM, risk probe)
./build.sh device   # dist/pbmonitor.app  (ARM)
./build.sh host     # native build of the core + ctest (build-host/)
./build.sh clean    # remove build-arm-*/, build-host/, dist/
```

The first ARM build creates the Docker image `pbmonitor-sdk:6.5-SDK-B288`. It
shallow-clones the PocketBook SDK (https://github.com/pocketbook/SDK_6.3.0, branch 6.5,
pinned to commit `dd8de463733a2bc0d53d1214b64734586fac427e`) into `/tmp/sdk-6.5`,
because the toolchain hard-codes that path. The image is `linux/amd64` and runs under
emulation on Apple Silicon. Later builds reuse the image.

Environment overrides:

- `PB_SDK`: SDK branch/platform, default `6.5/SDK-B288` (e.g. `5.19/SDK-A13`). Each
  value gets its own image tag.
- `PB_SDK_REF`: SDK commit to check out. Change it together with `PB_SDK`.
- On the host, `PBM_DATA_DIR` overrides the data directory (compiled default
  `/mnt/ext1/pbmonitor`).

After an ARM build, `build.sh` prints `file` output and the `NEEDED` libraries, for
example `libinkview.so libcurl.so.4 libpthread.so.0 libdl.so.2 libc.so.6`. All of
these are part of the device firmware.

## Install

1. Connect the reader over USB and choose **PC link** on the device.
2. Copy `dist/pbmonitor.app` to `<drive>/applications/`.
3. Create the folder `<drive>/pbmonitor/` and copy `pbmonitor.cfg.sample` into it as
   `pbmonitor.cfg`. Set `server_url` to your server, e.g. `http://192.168.1.10:8080`.
4. Eject the drive and unplug the cable.
5. On the device, open **Applications → pbmonitor**.

The log goes to `<drive>/pbmonitor/pbmonitor.log`.

### Spike (run this first)

Install `dist/pbspike.app` the same way, with `server_url` set in
`<drive>/pbmonitor/pbmonitor.cfg`, and start `pbspike` from Applications. It shows the
firmware, model, sleep mode, which power and network APIs the firmware exports, the
Wi-Fi connect result and `GET <server_url>/api/health`. Then it logs a heartbeat every
30 s to `<drive>/pbmonitor/spike.log`.

The **Menu** key opens the experiment menu (tap an item):

| item | what it does |
| --- | --- |
| *E1 Wi-Fi off 30 s / 120 s* | Wi-Fi off/on cycles (off, wait, on + connect + `GET /api/health`): timings, failures, a summary every 10 cycles |
| *E2 suspend* (all variants, or *E2a*–*E2d*) | CPU suspend with the screen left as it is, 3 cycles of 60 s per variant: whether the wake timer fires, the clock gaps, Wi-Fi after the wake |
| *E3 power_supply* | Dumps `/sys/class/power_supply/*`, then current/voltage samples with Wi-Fi on, off and on again |
| *E4 Wi-Fi idle* | 60 min with Wi-Fi on and no `NetMgrPing`: does it stay connected? |
| *Stop experiment* | Ends the running experiment |
| *Exit* | Restores the sleep settings and ends the app |

Only the menu's *Exit* ends the app; no key does (the power key must not end an E2
run). With no experiment running, Left/Right step through the bitmap test screens.
Each experiment ends with an `E1 RESULT` … `E4 RESULT` line in `spike.log`; send that
file back.

## Usage

Start **pbmonitor** from Applications. It shows "Connecting to <server_url>" until the
first state arrives. Then it shows one page of the dashboard: a header and a grid of
widgets. While it runs, the reader does not go to sleep or power off. Leaving the app
restores the previous sleep settings. Wi-Fi stays as it is.

The app hides the firmware status bar (panel) and uses the whole 758x1024 screen. The
header shows:
- line 1: the page title (or the dashboard title), and the connection status on the right;
- line 1 right: `POLL 15m`, the shown page's refresh period (or `NO WIFI`, `RETRY`,
  `CONNECTING`);
- line 2: `Updated HH:MM:SS`, the time the shown page last **changed** (a check that
  finds nothing new does not move it and does not touch the screen), and any error;
  on the right the page (`2/3`, only with more than one page) and the battery
  (`BAT 87%`, or `CHG 87%` while charging). The battery is read every 30 s. On its
  own it redraws the header only when it moved by 5% or the charger was plugged in or
  out; smaller changes show with the next redraw that happens anyway.

### Pages and widgets

The server sends `pages`, each a grid of widgets: `tile` (a value), `line`, `bar` and
`donut` charts. Widgets can span several cells (`w`, `h`); the page sets the grid
(`cols`, `rows`). Widgets that do not fit are left out and counted as "+N more" in the
footer. An unknown widget type shows a placeholder. The details are in
`../docs/protocol.md`. The app keeps the shown page by its id, so it stays on the same
page across updates; if the page disappears, it shows the nearest one.

### Weather and map widgets

- `weather`: current conditions (icon, temperature, condition text), up to 6 facts,
  and a chart of the next hours with the past part shaded and a marker at "now".
- `map`: a grayscale picture rendered by the server (with the demo server: a weather
  map 734x864, one page). The state only names it (`src`, `width`, `height`); the app
  downloads `<server_url><src>` (raw 8-bit gray, `GET /api/map.gray` in the protocol)
  on a second worker thread with its own connection, beside the polling. It downloads
  only while the map's page is shown and its `src` differs from the image it has (at
  once on a switch to that page), and only the first `map` widget of that page with a
  valid `src` and size (at most 1024 px a side and 768 KiB). Leaving the page keeps
  the image. Until the image is there
  the widget shows "loading map", or the download error while there is no image. A
  failed download is retried after 5 s, doubling up to 60 s; a new `src` is tried at
  once. The image must have exactly `width` x `height` bytes; anything else is an error.

Log lines: `img: got /api/map.gray?v=... 734x864 in 0.4 s` after each download, and
`img: <src> error: <text>, retry in N s` (warn) after a failed one. `img: worker start`
/ `img: worker end` frame the thread's life.

### Configuration (`<drive>/pbmonitor/pbmonitor.cfg`)

If the file is missing at start, the app writes the commented sample there and uses
the defaults. Format: `key = value`, `#` starts a comment.

| key | default | meaning |
| --- | --- | --- |
| `server_url` | `http://192.168.1.10:8080` | Base URL of the server; a trailing `/` is removed |
| `poll_interval_sec` | `300` | Default seconds between requests, for pages whose server sends no `refreshSec` (5–86400) |
| `refresh_min_sec` | `30` | Shortest refresh the app accepts from a page's `refreshSec` (5–3600) |
| `full_refresh_every` | `20` | Full e-ink refresh after this many partial updates (1–1000). Lower it (e.g. `10`) if gray charts leave ghosting |
| `log_level` | `info` | `error`, `warn`, `info` or `debug` |
| `deep_idle` | `0` | `1` = deep idle: on long-period pages, Wi-Fi off and the device suspends between polls (see below) |
| `deep_idle_min_sec` | `300` | Shortest page period that uses deep idle (60–86400) |

Numbers outside their range are clamped. Bad lines are listed in the log and
ignored. The app only polls: the old keys `mode` and `sse_timeout_sec` are
ignored with a warning in the log. Changes take effect the next time the app starts.

The app polls only the page it shows (`GET /api/state?page=<id>` with that page's
ETag), every `refreshSec` of that page (or `poll_interval_sec`), never more often than
`refresh_min_sec`. On a page switch it fetches at once if the page's last check is at
least one period old.

The header turns black with **STALE** when the shown page has not been checked for
`2 × its period + 20` s.

The screen is only updated when something on it changed: a partial update of the
changed area, and a full (flashing) refresh on a page switch, a layout change, *Full
redraw*, and after every `full_refresh_every` partial updates. A page switch draws the
page at once from the data the app has; if the fetch that follows brings a change, a
partial update shows it. While the app is idle it checks its queue every 5 s (every
0.5 s for 10 s after a key, a page switch or a refresh, and while a map image is
being downloaded). If Wi-Fi is down,
the app turns it on and connects to the known network, at most once every 30 s.

**Deep idle** (`deep_idle = 1`, off by default). When the shown page's period is at
least `deep_idle_min_sec` (trends, weather and map with the demo server; not the 60 s
overview), the last poll went well, no map image is on its way, the menu is closed and
10 s have passed since the last key, the app turns Wi-Fi off (`NetDisconnect` +
`WiFiPower(0)`), sets a hard timer for 15 s before the page is due and allows sleep
(`iv_sleepmode(1)`). The firmware then suspends; the dashboard stays on the screen. The
timer, or any key, wakes it: Wi-Fi comes back (about 6 s), the page is polled when due,
and the app goes back to deep idle. Keys switch pages as usual; on a short-period page
the app stays awake. If the reconnect after a wake fails twice in a row, deep idle is
turned off until the app restarts. The header keeps showing LIVE during the planned
reconnect, the battery is read on every wake, and the heartbeat (every 10 min by
BOOTTIME) is checked on each entry and wake. Exiting during deep idle powers Wi-Fi back
on (`WiFiPower(1)`). Log lines: `deep idle #N: ...` (entry),
`deep idle wake (timer|key|...): slept X s by BOOTTIME, Y s by MONOTONIC`,
`deep idle: reconnect ok in N ms`, and the heartbeat's `current N uA` and
`deep idle on: N times, S s slept`.

### Controls

| input | action |
| --- | --- |
| **Menu** key, or tap the header (top 100 px) | Menu: *Refresh now*, *Full redraw*, *Reconnect Wi-Fi*, *Exit* |
| **Prev** / left key | Previous page (wraps round to the last) |
| **Next** / right key | Next page (wraps round to the first) |
| **Back** or **Home** key | Exit |

*Refresh now* asks the server for fresh data; *Full redraw* repaints the screen with a
full refresh, which clears e-ink ghosting.

Waking the reader, or returning to the app from another one, redraws the screen and
asks the server for fresh data if the shown page is due (*Refresh now* always asks).

### Log

`<drive>/pbmonitor/pbmonitor.log`, rotated to `pbmonitor.log.1` at 256 KB. It records
the start (firmware, model, config), the screen and panel values (`screen before:` /
`screen after:`), every key code and key event, page turns, battery charging changes, connection changes, map image downloads and
errors (`img:`), and a
heartbeat every 10 min (uptime, battery, network, connection state).
