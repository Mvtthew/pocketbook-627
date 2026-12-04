# pbmonitor: InkView dashboard for PB627 (fw U627.6.5.2898): implementation plan

Every developer reads **Section 0** (shared contracts) plus their own section. Root: `device/`. No commits.
Schedule: **Wave 1 (parallel):** J1, J2, J4. **Wave 2 (parallel):** J3, J5. **Then:** J6 (manual, on device). Run the J1 spike on the device as early as possible: its result can change the SDK choice.
Sources: protocol `docs/protocol.md`, demo server `server/` (`npm run dev`; env PORT, PING_SEC, DEMO_INTERVAL_SEC), SDK research `.dwa/run/agents/23b6505c-…/report.md`.

## 0. Shared contracts (all jobs)
Layout: `src/` app code, `third_party/cJSON.{c,h}`, `tests/test_*.c`, `tools/hostcli.c`, `spike/spike.c`. Device data dir `PBM_DATA_DIR` (compile define, default `/mnt/ext1/pbmonitor`, the USB drive root; overridable by env `PBM_DATA_DIR` on host): `pbmonitor.cfg`, `pbmonitor.log`.
Rule: **only `main.c`, `ui.c`, `platform.c` may include `inkview.h`.** Everything else builds on macOS with system libcurl. No InkView call from the worker thread, ever.
Headers (signatures fixed, so jobs can run in parallel):
```c
// config.h
typedef enum { MODE_POLL, MODE_SSE } sync_mode;
typedef struct { char server_url[256]; sync_mode mode; int poll_interval_sec, sse_timeout_sec, full_refresh_every, log_level; } pbm_config;
void config_defaults(pbm_config*);
int  config_load(pbm_config*, const char *path, char *err, size_t n); // 0 ok, 1 file missing (defaults kept), -1 bad line(s) (rest applied, err says which)
int  config_write_sample(const char *path);
// log.h  (levels 0 error,1 warn,2 info,3 debug; thread safe)
int log_open(const char *path, int level); void log_close(void);
void log_msg(int lvl, const char *fmt, ...); // macros LOGE LOGW LOGI LOGD
// state.h
typedef enum { ST_UNKNOWN, ST_OK, ST_WARN, ST_ERROR } tile_status;
typedef struct { char id[65], title[128], value[128], unit[32], detail[256], updated_at[32]; tile_status status; } tile_t;
typedef struct { long long version; char title[128], updated_at[32]; int n_tiles; tile_t *tiles; } dash_state; // max 32 tiles
dash_state *state_parse(const char *json, size_t len, char *err, size_t n); // NULL on error
void state_free(dash_state*); int tile_equal(const tile_t*, const tile_t*);
// sse.h
typedef void (*sse_event_cb)(void *ud, const char *event, const char *data, size_t len, const char *id);
typedef struct sse_parser sse_parser;
sse_parser *sse_new(sse_event_cb, void *ud, size_t max_event_bytes);
int  sse_feed(sse_parser*, const char *buf, size_t n);   // 0 ok, -1 overflow
long sse_retry_ms(const sse_parser*);  const char *sse_last_id(const sse_parser*);
void sse_reset(sse_parser*);  /* drop partial data, keep last_id+retry */  void sse_free(sse_parser*);
// shared.h  (worker <-> UI handoff)
typedef enum { CONN_STARTING, CONN_WAIT_NET, CONN_CONNECTING, CONN_LIVE, CONN_RETRY, CONN_STOPPED } conn_state;
typedef struct { pthread_mutex_t mu; pthread_cond_t cv;
  dash_state *pending; conn_state conn; char err[128]; time_t last_ok_wall; double last_ok_mono; unsigned seq; // worker -> UI
  int stop, force, net_ok, need_net; unsigned net_gen; } shared_t;                                             // UI -> worker
void shared_init(shared_t*, int net_ok_initial); double mono_now(void); // CLOCK_BOOTTIME if defined, else CLOCK_MONOTONIC
// net.h
int net_start(shared_t*, const pbm_config*, pthread_t*);  void net_stop(shared_t*, pthread_t); // stop=1, broadcast, join
// layout.h
typedef struct { int x, y, w, h; } rect;
int layout_grid(int sw, int sh, int header_h, int footer_h, int n, rect *out, int max); // returns tiles shown
```

## J1. Build system, Docker, spike app (Wave 1)
Files: `device/Dockerfile`, `device/CMakeLists.txt`, `device/build.sh`, `device/spike/spike.c`, `device/README.md` (build + install section), add `device/build-*/` to root `.gitignore` (`dist/` is already ignored).
- **One SDK variable:** `PB_SDK` (default `6.5/SDK-B288`, env override, e.g. `5.19/SDK-A13`), split by build.sh into `SDK_BRANCH`/`SDK_PLATFORM` build args, plus `PB_SDK_REF` = the commit SHA of branch 6.5 (get it with `git ls-remote https://github.com/pocketbook/SDK_6.3.0 refs/heads/6.5` and hard-code it as the default, so the SDK is pinned to the 6.5 firmware line).
- Dockerfile: `FROM --platform=linux/amd64 debian:bookworm-slim`; apt `git ca-certificates cmake make file binutils`; clone at `PB_SDK_REF` into `/tmp/sdk-${SDK_BRANCH}` (the toolchain hard-codes `/tmp/sdk-6.5/SDK-B288/`). If `arm_conf.cmake` points elsewhere, run the SDK's `bin/update_path.sh`. `ENV PB_TOOLCHAIN=/tmp/sdk-${SDK_BRANCH}/${SDK_PLATFORM}/share/cmake/arm_conf.cmake`. Tag `pbmonitor-sdk:${SDK_BRANCH}-${SDK_PLATFORM}`.
- CMake: option `PBM_HOST` (OFF = device). Library `pbm_core` = config log state sse shared net + third_party/cJSON. Device: `pbmonitor.app` = core + main ui layout platform, linked with `inkview curl pthread dl`; `pbspike.app`. Host: core + layout, `find_package(CURL)`, every `tests/test_*.c` becomes its own executable registered with ctest, plus `pbm_hostcli`. Flags `-std=gnu99 -Wall -Wextra -O2`, `-DPBM_DATA_DIR=…`. List sources explicitly; until J2–J5 deliver, guard missing files with `if(EXISTS)` so the spike builds now.
- `build.sh [device|host|spike|clean]`: device builds the image if missing, then runs `docker run --rm --platform linux/amd64 -v "$PWD":/project` with cmake `-DCMAKE_TOOLCHAIN_FILE=$PB_TOOLCHAIN -B build-arm-<branch>-<platform>` (one dir per SDK), copies the result to `dist/pbmonitor.app`, and prints `file` output plus `readelf -d` NEEDED libs (expect libinkview, libcurl.so.4, libpthread, libdl, libc). `host` runs a native `cmake -DPBM_HOST=ON -B build-host && ctest`.
- Spike `spike.c` (the cheapest way to settle the main risks): on EVT_INIT, log to `/mnt/ext1/pbmonitor/spike.log` the firmware `GetSoftwareVersion()`, `GetDeviceModel()`, `GetSleepmode()`, and whether `dlsym(RTLD_DEFAULT,"NetMgrPing")` was found; call `iv_sleepmode(0)`, `SetAutoPowerOff(0)`, `WiFiPower(1)`, `NetConnect(NULL)`; curl GET `http://<ip>:8080/api/health` (URL read from the cfg's `server_url`) and show the result on screen. Re-arm a `SetWeakTimer` every 30 s that logs a counter, `QueryNetwork()` and `GetBatteryPower()`, and calls NetMgrPing if found. Log every EVT_KEYPRESS code. Any key except Menu exits and restores the sleep settings.
- Install (README): USB-connect and choose "PC link"; copy `dist/pbmonitor.app` to `<drive>/applications/`; create `<drive>/pbmonitor/pbmonitor.cfg` from the sample; eject; open Applications → pbmonitor.
- **Done:** `./build.sh spike` and `./build.sh device` (once the other jobs land) produce ELF 32-bit ARM files in `dist/`; `./build.sh host` runs ctest; a fresh clone builds with only Docker installed.

## J2. Core libraries + unit tests (Wave 1)
Files: `src/config.{c,h}`, `src/log.{c,h}`, `src/state.{c,h}`, `src/sse.{c,h}`, `third_party/cJSON.{c,h}` + `third_party/cJSON.LICENSE` (cJSON v1.7.18, MIT, unmodified), `device/pbmonitor.cfg.sample`, `tests/test_config.c`, `tests/test_state.c`, `tests/test_sse.c`, `tests/testutil.h` (tiny CHECK macro, no framework). Signatures: Section 0.
- config: `key = value` lines, `#` comments, whitespace trimmed, unknown keys warned and ignored, values clamped. Keys/defaults: `server_url=http://192.168.1.10:8080` (base URL; trailing `/` stripped), `mode=sse` (`poll|sse`), `poll_interval_sec=30` (5–3600), `sse_timeout_sec=40` (20–600; protocol says 2.5× ping), `full_refresh_every=20` (1–1000 partial updates), `log_level=info` (`error|warn|info|debug`). `config_write_sample` writes the commented sample (same text as `pbmonitor.cfg.sample`).
- log: `[YYYY-mm-dd HH:MM:SS] LVL [ui|net] msg` (thread tag from a `pthread_equal` against the main thread recorded in `log_open`), mutex, `fflush` per line, rotate at 256 KB to `.log.1`. stdio only. With a NULL path it writes to stderr (host).
- state: cJSON parse. Missing/invalid `tiles` → error. Per tile: missing `id` → skip it; `unit`/`detail` absent → ""; unknown status → ST_UNKNOWN; ignore unknown fields; `version` as a double → long long. Copy strings with UTF-8-safe truncation (never cut a multibyte sequence; cJSON already decodes `\uXXXX` to UTF-8). Cap at 32 tiles.
- sse: incremental parser per the WHATWG rules. Accept `\n`, `\r\n` and `\r` line ends, including CR/LF split across feeds. Lines starting with `:` are comments. Fields `event`, `data` (several joined with `\n`), `id` (ignored if it contains NUL), `retry` (digits only). Dispatch on a blank line if data was seen; event defaults to `message`; then reset event/data. Overflow beyond `max_event_bytes` (1 MB) → -1.
- Tests: config (defaults, missing file, bad values clamped, comments, CRLF); state (protocol.md example, missing unit/detail, bad status, non-ASCII `é` → UTF-8, truncation, garbage JSON → NULL); sse (server's exact frames `retry: 5000\n\nid: 1\nevent: state\ndata: {...}\n\n`, `: ping\n\n`, byte-by-byte feeding, CRLF, multi-line data, overflow).
- **Done:** all three tests pass under `./build.sh host` (or plain `cc` if J1 is not finished), no warnings, ASan clean (`-fsanitize=address` on host).

## J3. Network worker + handoff + host integration (Wave 2; needs J2)
Files: `src/shared.{c,h}`, `src/net.{c,h}`, `tools/hostcli.c`, `tests/integration.sh`.
- `curl_global_init` is called by the caller (main or hostcli) **before** `net_start`. One easy handle per connection. Always set `NOSIGNAL=1`, `CONNECTTIMEOUT=10`, `TCP_KEEPALIVE=1`, and User-Agent `pbmonitor/0.1`. Plain HTTP only (device TLS is old).
- Poll mode: `GET {url}/api/state` with `TIMEOUT=20` and `If-None-Match: <etag>` once known; a header callback captures `ETag`; body buffer capped at 256 KB. 200 → `state_parse` → publish. 304 → touch `last_ok` only. Anything else → error. Then `pthread_cond_timedwait` for the interval (wakes early on `stop`/`force`).
- SSE mode: `GET {url}/api/events`, `TIMEOUT=0`, headers `Accept: text/event-stream`, `Cache-Control: no-cache`, `Last-Event-ID: <last id>` if any. WRITEFUNCTION checks HTTP 200 (via `curl_easy_getinfo` on the first call, else abort), records `last_byte_mono`, and feeds `sse_feed`. The event callback only acts on `event=="state"` → parse → publish, remember id. `NOPROGRESS=0` + `XFERINFOFUNCTION` (runs at least once a second) returns 1 to abort when `stop`, `force`, or `mono_now()-last_byte_mono > sse_timeout_sec` (pings count as bytes). Backup: `LOW_SPEED_LIMIT=1`, `LOW_SPEED_TIME=sse_timeout_sec`.
- Backoff: after a failure wait `max(server retry, 5 s)` doubling up to 60 s, ±20 % jitter, reset after a successful 200. Poll errors use the same backoff, capped at max(poll_interval, 60).
- Network gating: before each attempt, if `!net_ok`, set `need_net=1`, conn=CONN_WAIT_NET, then cond-wait in 2 s steps until `net_ok` or `stop`. When `net_gen` changed since the last attempt, call `res_init()` in the worker (the resolver state is per thread). On CURLE_COULDNT_CONNECT/RESOLVE/OPERATION_TIMEDOUT also set `need_net=1` (the UI re-checks Wi-Fi).
- Publish = lock; free the old `pending` if not taken; `pending=new`; set conn/err/last_ok_*; `seq++`; unlock. The worker never touches InkView. Log every transition at info, every byte chunk at debug.
- `hostcli --url U --mode poll|sse [--interval N] [--timeout N] [--seconds N]`: runs the worker with `net_ok=1` and prints `STATE v=<ver> tiles=<n>` / `CONN <state> <err>` lines on each `seq` change (checked every 200 ms).
- `integration.sh`: start `server/` (`PORT=18080 DEMO_INTERVAL_SEC=1 npx tsx src/index.ts`). Check: (a) sse 8 s → ≥5 STATE lines; (b) poll interval 5 for 12 s → ≥2 STATE, with a 304 seen in debug logs when the server runs `DEMO_INTERVAL_SEC=0`; (c) kill the server for 8 s, restart → CONN RETRY then LIVE plus a new STATE; (d) `PING_SEC=60` with `--timeout 10` → a timeout reconnect within ~12 s.
- **Done:** integration.sh passes on macOS, ASan/TSan clean, and `net_stop` returns within 2 s in both modes.

## J4. Layout + rendering (Wave 1; InkView APIs from SDK `inkview.h`)
Files: `src/layout.{c,h}`, `src/ui.{c,h}`, `tests/test_layout.c`.
`ui.h`: `typedef struct { conn_state conn; sync_mode mode; int poll_interval; time_t last_ok_wall; int stale; const char *err; } ui_status; void ui_init(const pbm_config*); void ui_render(const dash_state*, const ui_status*, int force_full); void ui_close(void);`
- Screen: `ScreenWidth()/ScreenHeight()` (758×1024 portrait; never hard-code). Header 0–100 px, footer the bottom 36 px, margin and gap 12 px.
- layout_grid: 2 columns for n ≤ 12, 3 columns for 13–18; more than 18 → show 18 (the footer says "+N more"). Tile height = min(280, (avail − gaps)/rows). The 6 demo tiles → 3 rows of 361×280. Pure C, unit tested (n=0,1,6,12,13,40; no overlap, inside the screen).
- Fonts (open once in ui_init): `LiberationSans-Bold` 32 (header title), 24 (tile title), 72→56→40→28 (value: pick the largest whose `StringWidth` fits the tile minus the unit), `LiberationSans` 24/20 (unit, detail, header line 2). If OpenFont returns NULL, fall back to the `DEFAULTFONT`/`DEFAULTFONTB` macros. Long text: `DrawTextRect` with an ellipsis flag (check the flag name in the header).
- Header: line 1 title (from state, else "pbmonitor"); right-aligned `SSE ● live` / `POLL 30s` / `CONNECTING` / `NO WIFI` / `RETRY`. Line 2: `Updated HH:MM:SS` (localtime of last_ok_wall) + error text. When `stale`: the whole header is inverted (black, white text) with `STALE`. 2 px black rule under it.
- Tile styles (greyscale, the text label always present so colour is never the only cue): ok = white fill, 1 px black border, badge `OK`; warn = light-grey fill (0xCCCCCC), 3 px border, badge `WARN`; error = black fill, white text, badge `ERROR`; unknown = white fill, DGRAY border and text, value shown as given or `?`, badge `?`. Layout inside a tile: title top-left, badge top-right, value + unit centred, detail bottom-left.
- Refresh policy (state kept in ui.c): keep the last rendered tile array + header string. Always draw the whole frame into the buffer, then push: `FullUpdate()` if force_full, the first frame, tile count/order/layout changed, or `partials >= full_refresh_every` (reset the counter). Otherwise one `PartialUpdate` of the bounding box of the changed tiles + header + footer, however many tiles changed. Nothing changed → no update at all (a 304 costs no flash).
- **Done:** test_layout passes on host. The UI is checked visually in J6 (no host renderer).

## J5. App main, always-on, platform (Wave 2; needs J2–J4 headers)
Files: `src/main.c`, `src/platform.{c,h}`.
`platform.h`: `void plat_awake_begin(void); void plat_awake_end(void); void plat_keepalive(void); int plat_net_up(void); int plat_net_connect(void);`
- platform.c: awake_begin saves `GetSleepmode()` then calls `iv_sleepmode(0)` and `SetAutoPowerOff(0)` (bool in 6.5). awake_end calls `iv_sleepmode(saved)` and `SetAutoPowerOff(1)`. keepalive: NetMgrPing via `dlsym(RTLD_DEFAULT,…)` resolved once (NULL → skip, logged once), then re-assert `iv_sleepmode(0)`. net_up = `(QueryNetwork() & NET_CONNECTED) != 0`. net_connect: `WiFiPower(1)`, then `NetConnectSilent(NULL)` if declared in the SDK header, else `NetConnect(NULL)`; result logged; at most once per 30 s.
- EVT_INIT, in this order: (1) mkdir data dir, `config_load` (missing → `config_write_sample`), `log_open`, log fw/model/config; (2) `plat_awake_begin()`; (3) `curl_global_init(CURL_GLOBAL_ALL)`; (4) `ui_init`, render "Connecting to <url>" + FullUpdate; (5) `shared_init(&sh, plat_net_up())`; `net_start`; (6) `SetWeakTimer("pbm_tick", tick, 500)`, `SetWeakTimer("pbm_keep", keep, 30000)`.
- tick (main thread, re-arms itself): every 4th call (2 s) set `net_ok=plat_net_up()`; if `need_net` and !net_ok → `plat_net_connect()`, then `net_gen++`, `need_net=0`. Lock; if `seq` changed, take `pending` (set NULL) and copy conn/err/last_ok; unlock; compute stale (mono now − last_ok_mono > poll: 2×interval+20; sse: sse_timeout_sec); render if anything changed, including the stale flag. A taken state becomes `current` (the old one is freed).
- keep: `plat_keepalive()`; every 20th call log a heartbeat (uptime, battery, net, conn, ticks counted). EVT_FOREGROUND/EVT_SHOW: full redraw + `force=1` (a wake from suspend reconnects at once). EVT_BACKGROUND: skip rendering, worker keeps running.
- Input: KEY_MENU or a tap in the header (EVT_POINTERUP, y < 100) → `OpenMenu` with Refresh now / Full redraw / Reconnect Wi-Fi / Exit. Refresh now: `force=1`, broadcast. Full redraw: `ui_render(...,1)`. Reconnect: `plat_net_connect()`. Exit: `CloseApp()`. KEY_PREV = refresh now, KEY_NEXT = full redraw, KEY_BACK/KEY_HOME = exit. Log unknown keys at debug.
- EVT_EXIT, in this order: ClearTimer(tick), ClearTimer(keep); `net_stop` (≤2 s); `plat_awake_end()`; state_free; `ui_close`; `curl_global_cleanup`; `log_close`. Leave Wi-Fi as it is.
- Handoff, and the fallback if it is unsafe: the mechanism is the mutex+seq handoff polled by the 500 ms main-thread timer (InkView is never touched off the main thread). Do **not** use SendEvent from the worker (thread safety unknown). If the device shows crashes or hangs related to the pthread/curl worker, the fallback is single-threaded: the same net.c state machine driven by `curl_multi_perform` (non-blocking) from the tick timer. Keep net.c's per-mode step logic separable for that.
- **Done:** `./build.sh device` → `dist/pbmonitor.app`, and it passes J6 steps 2–6.

## J6. Device verification (manual, user; risks + how to check)
1. **Platform B288 vs A13** (unconfirmed): spike launches and draws. If it doesn't appear or crashes → `PB_SDK=5.19/SDK-A13 ./build.sh spike`.
2. **libcurl.so.4 on the device / glibc match:** spike shows `/api/health` ok. Failure to start while the hello part works → static-link curl from the sysroot.
3. **Data path `/mnt/ext1`:** spike.log appears at `<drive>/pbmonitor/`.
4. **Always-on:** USB power, Settings → Saving power at maximum, run 4 h. The log heartbeats must be no more than 31 s apart (check timer gaps too). Check whether plugging USB shows a PC-link dialog that pauses the app (pick "Charge").
5. **Wi-Fi:** turn the router AP off for 3 min → log shows NO WIFI → connect → LIVE. Also whether NetMgrPing was found, and whether NetConnect shows a dialog or blocks the UI for too long.
6. **SSE dead-link detection:** pull the server's network cable → reconnect within about 40 s plus backoff. Server restart → new version shown.
7. **Power button / cover:** press it → does the app suspend? On wake: EVT_FOREGROUND → reconnect. CLOCK_BOOTTIME counts the suspended time.
8. **Keys / OpenMenu signature / font names / DrawTextRect ellipsis flag:** check `inkview.h` in the pinned SDK at build time; on the device, read key codes from the debug log.
9. **Ghosting:** after 1 h of 1 s demo changes, judge it by eye and tune `full_refresh_every`. If PartialUpdate shows grey artefacts, test `full_refresh_every=5`.
10. **Clock/timezone:** the header time uses the device clock. If it is wrong, show the server `updatedAt` (UTC) instead.
11. **Build snags:** SDK repo size/LFS, x86 clang under Rosetta, the hard-coded `/tmp/sdk-6.5` path (J1 handles it with update_path.sh).

Not confirmed from code or docs: everything in J6, the exact signatures of `SetAutoPowerOff`, `NetConnectSilent`, `OpenMenu`, `GetSleepmode`, and the key macros in the 6.5 header (J1/J5 must read the pinned `inkview.h`), and whether weak timers keep firing with sleep disabled (spike step 4; if not, switch to `SetHardTimer`).
