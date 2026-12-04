# pbmonitor — always-on monitoring dashboard for PocketBook PB627

A native InkView app for a PocketBook Touch Lux 4 (PB627, firmware U627.6.5.x, 758x1024 e-ink, B288 platform). It shows a dashboard served by a LAN server, by polling only the shown page at that page's own period (`refreshSec`, power saving), and keeps the device awake while it runs.

## Layout
- `server/`: Node/TS demo server (built-in `node:http`). Endpoints: `GET /api/state` (ETag/304; `?page=<id>` gives a per-page ETag), `GET /api/health`, `POST /api/tiles/:id`.
- `docs/protocol.md`: the server↔device contract. **This is the source of truth.** Change it together with the server, the device parser and the tests of both.
- `docs/device-plan.md`: the original design. Section 0 has the module contracts.
- `device/`: the C app (`pbmonitor.app`).
  - `src/main.c`, `ui.c`, `widgets.c`, `platform.c`: the UI thread. These are the only files that may include `inkview.h`. `widgets.c` holds the per-type renderers (`widget_draw`).
  - `src/net.c`: the libcurl worker thread (polls only the shown page with its own ETag and period, backoff, map image only while its page is shown). It must **never** call InkView.
  - `src/shared.{c,h}`: the mutex/condvar handoff between the worker and the UI (`pending` state + `seq`, `need_net`/`net_ok`/`net_gen`, `force`, `stop`).
  - `src/config`, `log`, `state`, `layout`, `chart`: pure C (`chart.c` is the chart math: grays, ranges, bar/donut geometry, legend). They also build and are tested on macOS.
  - `third_party/cJSON`: vendored and unmodified.
  - `spike/`: a small probe app used to check device APIs.
  - `tools/hostcli.c`: runs the network worker on the Mac.

## Build and test (run from `device/` unless noted)
- `./build.sh host`: native build plus ctest unit tests. Needs `brew install cmake`.
- `tests/integration.sh`: runs hostcli against the real demo server. Run `npm install` in `server/` first.
- `./build.sh device`: ARM build in Docker (linux/amd64 image, SDK_6.3.0 branch 6.5, pinned via `PB_SDK_REF`) → `dist/pbmonitor.app`. **Docker Desktop must be running;** ask the user to start it rather than starting it yourself.
- `./build.sh spike`: builds `dist/pbspike.app`.
- Server (from `server/`): `npm test`, `npm run build`, `npm run typecheck`, `npm run dev` (port 8080, `HOST=0.0.0.0`).
- Before calling a change done: no compiler warnings, and host tests, integration and the device build all pass.

## Pages and widgets (protocol v2; `docs/protocol.md` is the source of truth)
- The document is `pages[]` → `widgets[]`. Widget types: `tile`, `line`, `bar`, `donut`; any other type draws an "unsupported: <type>" placeholder.
- Grid: `cols` 1–4, missing/0 = auto (2, or 3 above 12 widgets). `rows` 1–6, missing/0 = auto (rows used, at least 3).
- `w`/`h` are spans in cells (missing/<1 = 1, cut to the grid). `layout_flow` places widgets in order at the first free spot from the previous one; it never moves backwards.
- The first widget that does not fit and all after it are not drawn; the footer shows "+N more".
- A v1 document (root `tiles`, no `pages`) is still parsed as one page `main` of 1x1 tiles.
- Pages may carry `refreshSec` (overview 60, trends 300, weather 900, map 900, radar 300). The device period is `refreshSec`, or `poll_interval_sec` (300) when it is missing, kept between `refresh_min_sec` (30) and 86400. SSE was removed on purpose (power); do not add it back.
- Chart grays come from `chart_shade` (palette by index or `shade` 0–15). Never use `PartialUpdateBW` or `DynamicUpdate`.

## Adding a widget type
1. Server (`server/src/state.ts`): `WIDGET_TYPES`, the `Widget` union, new fields in `WIDGET_KEYS`/`orderedWidget`; then the demo and a test.
2. `docs/protocol.md`: its section.
3. Device: a `widget_kind` value in `state.h` and its parsing in `parse_widget` (`state.c`), plus a `test_state` case. `widget_equal` needs nothing (memcmp; keep the calloc rule).
4. Device: a renderer in `widgets.c` and its case in the `widget_draw` switch. Pure geometry goes in `chart.c` with a `test_chart` case.

## Device facts (verified on hardware)
- libcurl 7.82.0 (NSS, c-ares) is on the device and in the sysroot. Use plain HTTP to a LAN IP.
- The always-on sequence works: `iv_sleepmode(0)`, `SetAutoPowerOff(0)`, `WiFiPower(1)`, `NetConnectSilent`. `NetMgrPing` exists, and a 30 s weak-timer keepalive is used. Sleep settings are restored on exit.
- Power (spike, verified on the device, 2026-12-04): `/sys/class/power_supply/battery/current_now` (uA) and `voltage_now` work. Awake with Wi-Fi on idle: about 135 mA; Wi-Fi off but awake: about 107 mA; the battery is 1500 mAh. The firmware does **not** suspend while Wi-Fi is connected (GoSleep returns at once, ForcingSleep does nothing). With Wi-Fi off plus `iv_sleepmode(1)` and `SetHardTimer`, it suspended for 60 s and the timer woke it on time. The app screen stays visible during the suspend (no sleep picture). Reconnecting after the wake took about 6 s (WiFiPower 1.5 s + NetConnectSilent 4.7 s). CLOCK_MONOTONIC condvar deadlines do not count suspended time; use BOOTTIME.
- Key codes are InkView `IV_KEY_*`, not linux `KEY_*`. Every key code is logged at info level; use those log lines to confirm mappings.
- Page keys: LEFT/PREV/PREV2 go back, RIGHT/NEXT/NEXT2 go forward, wrapping round. Refresh and Full redraw are in the menu only.
- The header shows the battery as "BAT 87%" or "CHG 87%" (charging).
- Screen offset (verified on the device, 2026-12-04): with the default firmware panel the app framebuffer is shifted by 75 px, wrapping at 1024. `SetPanelType(PANEL_DISABLED)` at init (`platform.c`) fixes it: the log shows `fb_offset=75` before and `fb_offset=0` after. Do not remove it.
- The left/right buttons arrive as key codes 0x18/0x19. Page switching is confirmed working on the device.
- On the device, config and log are in `/mnt/ext1/pbmonitor/` (the USB drive's `pbmonitor/` folder): `pbmonitor.cfg` and `pbmonitor.log`. Install by copying `dist/pbmonitor.app` to the drive's `applications/` folder.
- The device takes screenshots as BMP. Convert them with `sips -s format png` to view them.

## Conventions
- C: `-std=gnu99 -Wall -Wextra`, no warnings allowed. Run host tests under ASan/UBSan (TSan for the network code).
- Keep the JSON ASCII-safe. The server sends values as preformatted strings, so the device does no number formatting.
- E-ink: draw the whole frame into the buffer, then use partial updates for changed areas and a full refresh every `full_refresh_every` updates or when the layout changes. Do nothing when nothing changed.
- Work happens on `main`. Do not commit unless the user asks.
- `device/pbmonitor.cfg` is the local config with a real LAN address and is gitignored; the template is `pbmonitor.cfg.sample`.
