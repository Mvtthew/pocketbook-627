# pbmonitor

An always-on monitoring dashboard for the **PocketBook Touch Lux 4 (PB627)**. It's a native InkView app that shows pages of widgets (tiles, line, bar and donut charts) served by a small server on your LAN. It polls the page it shows, at the period the server sets for that page, and keeps the device awake and on Wi-Fi while it runs.

| Overview | Trends |
|---|---|
| ![Overview page](docs/screens/overview.png) | ![Trends page](docs/screens/trends.png) |

*Real device screenshots (758×1024, firmware U627.6.5.2898).*

## Features
- **Server-defined pages.** The server sends `pages[]` → `widgets[]` (`tile`, `line`, `bar`, `donut`). The device shows unknown widget types as a placeholder, so new types can be added on the server first.
- **Per-page polling.** The device asks only for the page it shows, at that page's `refreshSec` (default `poll_interval_sec`, never below `refresh_min_sec`), with a per-page ETag, so a check where that page did not change is a `304` and costs almost nothing. The map image is downloaded only while the map page is shown.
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
   poll_interval_sec = 300   # for pages without refreshSec
   full_refresh_every = 20
   ```
5. Eject the drive and open **pbmonitor** from Applications.

## Hosting the server (Hetzner)
The server can run on a Hetzner Cloud VM in Docker, serving plain HTTP on port 80. First-time setup
is in [`deploy/hetzner/README.md`](deploy/hetzner/README.md). Then point the device at it with
`server_url = http://<VM IP>`.

To deploy a new version, run this from the repo root on your machine:
```sh
./deploy/hetzner/update.sh root@<VM IP>
# or set it once (e.g. in ~/.zshrc) and drop the argument:
export PBM_HOST=root@<VM IP>
./deploy/hetzner/update.sh
```
- From `server/` the same thing is available as `npm run update:server` (it uses `PBM_HOST` and
  `PBM_SSH_KEY`, or pass the host after `--`: `npm run update:server -- root@<VM IP>`).
- If the VM has a git clone in `/opt/pocketbook-627`, the script runs `git pull` there, so **commit
  and push first**. It warns you about local changes that would not be deployed.
- If there is no clone, it rsyncs your working copy over and keeps the VM's `.env`.
- It then rebuilds and restarts the container (`docker compose up -d --build`), removes old images and
  waits up to about 30 s for `http://<VM IP>/api/health`. If that fails, it prints the command to see
  the logs.
- If the repo is somewhere else on the VM, set `PBM_REMOTE_DIR=/path/on/vm`.
- It needs SSH key access to the VM. To use a specific key (`ssh -i`), set `PBM_SSH_KEY`:
  ```sh
  PBM_SSH_KEY=~/.ssh/my_rsa ./deploy/hetzner/update.sh root@<VM IP>
  # or put export PBM_SSH_KEY=~/.ssh/my_rsa next to PBM_HOST in ~/.zshrc
  ```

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
| [`server/`](server/README.md) | Node/TS demo server: `/api/state` (`?page=`, ETag/304), `/api/map.gray`, `/api/health` |
| [`device/`](device/README.md) | C app: build (Docker + SDK_6.3.0 branch 6.5, B288), tests, install |
| [`deploy/hetzner/`](deploy/hetzner/README.md) | Docker deployment to a Hetzner VM: `setup.sh`, `compose.yaml`, `update.sh` |
| [`docs/protocol.md`](docs/protocol.md) | Server↔device contract (the source of truth) |
| [`docs/device-plan.md`](docs/device-plan.md) | Original design and module contracts |
| [`CLAUDE.md`](CLAUDE.md) | Notes for coding agents: architecture rules, how to add a widget type |

## Tests
```sh
cd server && npm test
cd device && ./build.sh host && tests/integration.sh
```
