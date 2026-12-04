# pbmonitor

An always-on monitoring dashboard for the **PocketBook Touch Lux 4 (PB627)**. It's a native InkView app that shows pages of widgets (tiles, line, bar and donut charts) served by a small server on your LAN. It updates by SSE or by polling at an interval you set, and keeps the device awake and on Wi-Fi while it runs.

| Overview | Trends |
|---|---|
| ![Overview page](docs/screens/overview.png) | ![Trends page](docs/screens/trends.png) |

*Real device screenshots (758×1024, firmware U627.6.5.2898).*

## Features
- **Server-defined pages.** The server sends `pages[]` → `widgets[]` (`tile`, `line`, `bar`, `donut`). The device shows unknown widget types as a placeholder, so new types can be added on the server first.
- **Sync modes.** `sse` holds a live stream with ping timeout and reconnect. `poll` checks at an interval and uses ETag/304, so a check where nothing changed costs almost nothing.
- **Always on.** No auto-sleep or power-off while the app runs, Wi-Fi keepalive and automatic reconnect. The device's sleep settings are restored on exit.
- **E-ink aware.** Partial refresh of the areas that changed only, a periodic full refresh against ghosting, and nothing redrawn when nothing changed.
- **Header.** Page title, page `n/N`, connection state, last update time, and battery (`BAT 87%` / `CHG 87%`). The header turns black and shows `STALE` when data stops arriving.

## Quick start
```sh
# 1. Demo server (Node 20+)
cd server && npm install && npm run dev        # http://0.0.0.0:8080

# 2. Device app (needs Docker Desktop running)
cd device && ./build.sh device                 # -> device/dist/pbmonitor.app
```
3. Connect the reader over USB (**PC link**) and copy `device/dist/pbmonitor.app` to `<drive>/applications/`.
4. Create `<drive>/pbmonitor/pbmonitor.cfg` from [`device/pbmonitor.cfg.sample`](device/pbmonitor.cfg.sample):
   ```
   server_url = http://192.168.x.x:8080
   mode = sse                # or poll
   poll_interval_sec = 30
   full_refresh_every = 20
   ```
5. Eject the drive and open **pbmonitor** from Applications.

## Controls
| Input | Action |
|---|---|
| Left / Right buttons | Previous / next page (wraps around) |
| Menu key, or tap the header | Refresh now, Full redraw, Reconnect Wi-Fi, Exit |
| Back / Home | Exit |

The log is written to `<drive>/pbmonitor/pbmonitor.log`.

## Repository
| Path | What |
|---|---|
| [`server/`](server/README.md) | Node/TS demo server: `/api/state`, `/api/events` (SSE), `/api/health` |
| [`device/`](device/README.md) | C app: build (Docker + SDK_6.3.0 branch 6.5, B288), tests, install |
| [`docs/protocol.md`](docs/protocol.md) | Server↔device contract (the source of truth) |
| [`docs/device-plan.md`](docs/device-plan.md) | Original design and module contracts |
| [`CLAUDE.md`](CLAUDE.md) | Notes for coding agents: architecture rules, how to add a widget type |

## Tests
```sh
cd server && npm test
cd device && ./build.sh host && tests/integration.sh
```
