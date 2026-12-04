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
firmware, model, sleep mode, whether `NetMgrPing` exists, the Wi-Fi connect result and
`GET <server_url>/api/health`. Then it logs a heartbeat every 30 s to
`<drive>/pbmonitor/spike.log`. **Menu** keeps it running; any other key restores the
sleep settings and exits. Leave it running for a while with the cover closed or the
screen idle, then send `spike.log` back.

## Usage

Start **pbmonitor** from Applications. It shows "Connecting to <server_url>" until the
first state arrives. Then it shows one page of the dashboard: a header and a grid of
widgets. While it runs, the reader does not go to sleep or power off. Leaving the app
restores the previous sleep settings. Wi-Fi stays as it is.

The app hides the firmware status bar (panel) and uses the whole 758x1024 screen. The
header shows:
- line 1: the page title (or the dashboard title), and the connection status on the right;
- line 2: the time of the last update and any error, and on the right the page
  (`2/3`, only with more than one page) and the battery (`BAT 87%`, or `CHG 87%` while
  charging). The battery is read every 30 s.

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
  on a second worker thread with its own connection, beside the polling or the SSE
  stream. It downloads only when `src` changes, and only the first `map` widget with a
  valid `src` and size (at most 1024 px a side and 768 KiB). Until the image is there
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
| `mode` | `sse` | `sse`: one long connection, updates at once. `poll`: one request every `poll_interval_sec` |
| `poll_interval_sec` | `30` | Poll mode: seconds between requests (5–3600) |
| `sse_timeout_sec` | `40` | SSE mode: reconnect if nothing arrives for this long (20–600). Keep it about 2.5× the server ping interval |
| `full_refresh_every` | `20` | Full e-ink refresh after this many partial updates (1–1000). Lower it (e.g. `10`) if gray charts leave ghosting |
| `log_level` | `info` | `error`, `warn`, `info` or `debug` |

Numbers outside their range are clamped. Bad lines are listed in the log and
ignored. Changes take effect the next time the app starts.

The header turns black with **STALE** when no data has arrived for
`2 × poll_interval_sec + 20` s (poll) or `sse_timeout_sec` (SSE). If Wi-Fi is down,
the app turns it on and connects to the known network, at most once every 30 s.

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
asks the server for fresh data at once.

### Log

`<drive>/pbmonitor/pbmonitor.log`, rotated to `pbmonitor.log.1` at 256 KB. It records
the start (firmware, model, config), the screen and panel values (`screen before:` /
`screen after:`), every key code and key event, page turns, battery charging changes, connection changes, map image downloads and
errors (`img:`), and a
heartbeat every 10 min (uptime, battery, network, connection state).
