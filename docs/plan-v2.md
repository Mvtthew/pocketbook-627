# pbmonitor v2: implementation plan (pages, sized widgets, charts, battery, screen fix)

## Summary for user

**Cut-off screen: root cause and fix.** The screenshot is not just moved down. The whole frame is shifted in a circle by exactly **75 px**, wrapping round at 1024:
- the header rule drawn at y=98 appears at y=173;
- the first tile row drawn at y=112 appears at y=187;
- the bottom row, drawn at y=696–976, appears at y=771–1051, and its last 27 px wrap round to y=0–27.

InkView clips drawing past the edge; it never wraps it. So no app coordinate causes this: the offset is applied to the framebuffer after drawing. pbmonitor never calls `SetPanelType`. The 6.5 SDK's `inkview.h` has:
- `SetPanelType` and `GetPanelType`;
- `PANEL_DISABLED = 0`;
- a `PANEL_NO_FB_OFFSET` flag ("panel on, but no framebuffer offset");
- `PanelHeight()` and `PanelHeightFBOffset()`.

So with the default panel (the firmware status bar), the app's framebuffer is offset by the panel height.

**Fix:**
- Call `SetPanelType(PANEL_DISABLED)` at EVT_INIT, before the first drawing, and check it again on EVT_SHOW/EVT_FOREGROUND.
- The 1024 px fit is unchanged: 100 header + 12 + 864 content + 12 + 36 footer = 1024.
- The fix logs the panel and screen values at info level, so one device run confirms it.
- If the offset is still not 0 after the call, the code calls `iv_fullscreen()` and logs again.

**Protocol v2: pages, sized widgets, charts**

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

Layout rules:
- **The grid.** Each page is a grid of `cols` columns (1–4). When `cols` is missing, it is 2, or 3 if the page has more than 12 widgets. The rows are `rows` (1–6). When `rows` is missing, the grid has as many rows as the widgets use: at least 3, at most 6.
- **Widget size.** `w` and `h` are the widget's size in grid cells. A missing or invalid value is 1, and the size is cut to the grid. With 3 rows, a cell is 361×280 px (2 columns), which is what v1 tiles looked like.
- **Placement.** Widgets are placed in order. Each one goes to the first free spot that fits, scanning left to right and top to bottom, starting at the previous widget's spot. The flow never moves backwards, so a hole can stay and reading order is kept.
- **Overflow.** The first widget that does not fit, and every widget after it, is not drawn; the footer says "+N more".
- **Chart gray.** Each series or segment gets a gray from a fixed 6-step palette by its index, or `shade` 0–15 (0 = black, 15 = white). Line series 0, 1 and 2 also differ in style: thick, thin, dashed.

The device draws `tile`, `line`, `bar` and `donut`. Any other `type` gets a placeholder: the frame and title with "unsupported: <type>". The physical left/right buttons switch pages and wrap round. The header shows the page title, "2/3" and the battery.

---

## 0. Shared contracts (every job reads this; J-B writes them in step 0)

**Old format, decided:** the server sends only `pages` (protocol v2) and no longer sends `tiles`. The device still parses a v1 document (a root `tiles` array and no `pages`) as one page: `id "main"`, an empty title, `cols = rows = 0` (auto), and every tile a 1x1 `W_TILE`.

Auto columns give 2 columns for up to 12 widgets and 3 above, so v1 lays out exactly as today: 6 tiles → 3×2 at 361×280, and 13–18 tiles → 3 columns.

The cost of this decision: an old device binary shows "missing or invalid 'tiles' array" against the new server, so the device app and the server must be updated together.

**Decisions taken in this plan** (any can be revisited before the jobs start):
- **Size model: a column grid with `w`/`h` spans, placed in order.** Named sizes (S/M/L) were rejected: they still need a grid underneath and give less control. Why this one:
  - The layout code is about 40 lines of pure C and is host-tested.
  - `rows` can be given or left to auto.
  - Placing stops at the first widget that does not fit, so the shown widgets are always the first ones in order. `ui.c` keeps its `prev_w[i]` indexing, and "+N more" stays simple.
- **Multi-series:** line and bar take up to 3 series. Cost: about 1.5 KB per widget and one loop in the parser and the renderer. Without it a legend would be pointless.
- **Colors:** each series or segment index maps to a gray, and an optional `shade` (0–15) overrides it. There are no free RGB values: e-ink has 16 levels, and the device picks shades that contrast.
- **No numbers are formatted on the device.** Charts draw no y-axis numbers, and legends show labels only. The server puts "used 52%" into the label, or the range into `description`.
- **`description` and `detail` are separate fields.** `description` is a muted line under the title; `detail` stays the bottom line from v1.
- **Chart plot areas are always WHITE,** with the normal palette, whatever the status. The status shows in the border, the title and the badge. This avoids inverted or low-contrast grays on warn and error cells.

**Protocol rules (written into docs/protocol.md by J-C):**

Pages:
- `pages`: an array in display order. A device stores at most 8 pages.
- `pages[].id`: `[A-Za-z0-9_-]{1,64}`, stable. The device keeps the current page by this id. A page without an id is skipped.
- `pages[].title`: may be empty. The header then shows the dashboard `title`.
- `pages[].cols`: integer 1–4; missing or 0 = auto (2, or 3 when the page has more than 12 widgets). Values above 4 count as 4.
- `pages[].rows`: integer 1–6; missing or 0 = auto (the rows the widgets use, at least 3, at most 6). Values above 6 count as 6.
- `pages[].widgets`: an array in display order. A device stores 32 per page and shows at most cols×rows (at most 24). The rest are counted in "+N more".

Common widget fields:
- `type`: missing = `"tile"`.
- `id`: same pattern as page ids, unique across **all** pages. A widget without an id is skipped.
- `title`.
- `w`, `h`: integers. Missing, below 1 or not a number = 1. Fractions are truncated. Cut to the page grid.
- `description`: optional, muted, one line under the title. Skipped in cells shorter than 150 px.
- `status`: ok, warn, error or unknown. Any other value counts as unknown.
- `detail`: optional, bottom line. Left out when empty.
- `updatedAt`.

Type-specific fields:
- `tile`: `value`, `unit` (optional).
- `line`:
  - `series`: up to 3 objects `{label?, values: number[], shade?}`, oldest value first. The device keeps the last 120 numeric values of each series and skips non-numbers.
  - `min` / `max`: optional y range; default is the range of the data.
  - `value` / `unit`: optional headline, shown in the title row.
  - `legend`: boolean, default false.
- `bar`:
  - `series`, as for line, but the device keeps the **first** 24 values of each series (category order).
  - `labels`: optional strings, one per category, first 24. A non-string counts as "".
  - Bars are grouped side by side and grow from 0. `min`/`max` default to the data range including 0.
  - `value`, `unit` and `legend` as for line.
- `donut`:
  - `segments`: up to 6 objects `{label, value: number >= 0, shade?}`, drawn clockwise from 12 o'clock as shares of the sum. A negative or non-number value counts as 0.
  - `value` / `unit`: optional, drawn in the centre.
  - `legend`: boolean, default false.

Colors and legend:
- `shade`: integer 0–15 → gray `shade × 0x111111` (0 = black, 15 = white). Missing = palette by index: `0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888`.
- Legend entries: the series or segment labels, in order, with their swatch. Empty labels are left out.

Other rules:
- Unknown `type`: the device draws a placeholder. Names kept for later: `number`, `text`, `gauge`, `table`.
- Unknown fields are ignored. Versions, ETag and SSE are unchanged.
- v1 section: a root `tiles` array without `pages` is still accepted by devices.

### Step 0 files, written exactly (J-B, before anything else)

**`device/src/state.h`** (replaces the whole file):
```c
/* state.h: dashboard state model + JSON parser (cJSON). No InkView. */
#ifndef PBM_STATE_H
#define PBM_STATE_H

#include <stddef.h>

#define PBM_MAX_PAGES     8
#define PBM_MAX_WIDGETS   32   /* per page; more are counted, not stored */
#define PBM_MAX_SERIES    3    /* line/bar: later series are ignored */
#define PBM_MAX_POINTS    120  /* line: the last 120 values of a series are kept */
#define PBM_MAX_BARS      24   /* bar: the first 24 values and labels are kept */
#define PBM_MAX_SEGMENTS  6    /* donut: the first 6 segments are kept */
#define PBM_MAX_SPAN      8    /* w/h cut to 1..8 here; layout_flow clamps to the grid */

typedef enum { ST_UNKNOWN, ST_OK, ST_WARN, ST_ERROR } tile_status;
typedef enum { W_OTHER, W_TILE, W_LINE, W_BAR, W_DONUT } widget_kind;

typedef struct {
    char label[32];
    int shade;                       /* 0..15 (0 black, 15 white); -1 = palette by index */
    int n;                           /* values stored */
    float v[PBM_MAX_POINTS];         /* line: oldest first; bar: one per category */
} series_t;

typedef struct {
    char label[32];
    int shade;                       /* as in series_t */
    float value;                     /* >= 0; negative or not a number -> 0 */
} segment_t;

/* Every widget_t comes from calloc and is written field by field, so unused
 * bytes are 0 and widget_equal can memcmp. Copy widgets with memcpy. */
typedef struct {
    widget_kind kind;
    char type[24];                   /* as sent, cut UTF-8-safe; "tile" if missing */
    char id[65], title[128], value[128], unit[32];
    char description[256], detail[256], updated_at[32];
    tile_status status;
    int w, h;                        /* span in grid cells, 1..PBM_MAX_SPAN; 1 if missing */
    int legend;                      /* charts: 1 = draw the legend */
    int has_min, has_max;            /* line/bar y range */
    float min, max;
    int n_series;   series_t series[PBM_MAX_SERIES];        /* line, bar */
    int n_labels;   char labels[PBM_MAX_BARS][16];           /* bar categories */
    int n_segments; segment_t segments[PBM_MAX_SEGMENTS];   /* donut */
} widget_t;

typedef struct {
    char id[65], title[128];
    int cols, rows;                  /* grid; 0 = auto (layout_flow) */
    int n_widgets, n_widgets_total;  /* stored / valid in the document */
    widget_t *widgets;               /* calloc(min(array size, PBM_MAX_WIDGETS)) */
} page_t;

typedef struct {
    long long version;
    char title[128], updated_at[32];
    int n_pages, n_pages_total;
    int n_widgets_all;               /* stored widgets on all pages, for logs */
    page_t pages[PBM_MAX_PAGES];
} dash_state;

/* Parse a state document (protocol.md): `pages`, or a v1 `tiles` array as
 * one page "main". NULL on error, message in err (may be NULL). Strings
 * longer than the fields are cut at a UTF-8 boundary. Free with state_free. */
dash_state *state_parse(const char *json, size_t len, char *err, size_t n);
void state_free(dash_state *s);

int widget_equal(const widget_t *a, const widget_t *b);    /* memcmp of the struct */
int state_find_page(const dash_state *s, const char *id);  /* index or -1; s may be NULL */
int page_step(int cur, int n, int dir);                    /* (cur+dir) wrapped to 0..n-1; n<=0 -> 0 */

#endif
```

**`device/src/layout.h`** (replaces the whole file; `layout_grid` and `LAYOUT_MAX_TILE_H` go away):
```c
#ifndef PBM_LAYOUT_H
#define PBM_LAYOUT_H

/* Pure grid geometry. No InkView here, so it is unit tested on the host. */

#define LAYOUT_MARGIN     12   /* outer margin (left/right, below header, above footer) */
#define LAYOUT_GAP        12   /* gap between cells */
#define LAYOUT_MAX_COLS   4
#define LAYOUT_MAX_ROWS   6
#define LAYOUT_MIN_ROWS   3    /* auto rows never fewer: few widgets stay 280 px tall */
#define LAYOUT_MAX_SHOWN  (LAYOUT_MAX_COLS * LAYOUT_MAX_ROWS)   /* 24 */

typedef struct { int x, y, w, h; } rect;
typedef struct { int w, h; } layout_span;   /* size in cells */

/* Place n widgets in a grid between a header of header_h px and a footer of
 * footer_h px on a sw x sh screen.
 *   cols: 1..LAYOUT_MAX_COLS (larger is cut), 0 = auto: n <= 12 ? 2 : 3.
 *   rows: 1..LAYOUT_MAX_ROWS (larger is cut), 0 = auto: the rows the placed
 *         widgets use, at least LAYOUT_MIN_ROWS, at most LAYOUT_MAX_ROWS.
 *   spans[i]: widget i's size; < 1 counts as 1, w is cut to cols, h to the
 *         row limit. spans may be NULL (all 1x1).
 * In order, each widget goes to the first cell, left to right and top to
 * bottom starting at the previous widget's cell, where it fits without
 * overlapping. Stops at the first widget that does not fit, so the placed
 * widgets are always 0..k-1. Writes at most max rects and returns k
 * (0 if n <= 0, out is NULL or the cells would be empty). */
int layout_flow(int sw, int sh, int header_h, int footer_h, int cols, int rows,
                const layout_span *spans, int n, rect *out, int max);

#endif
```

**`device/src/chart.h`** (new; pure C, host-tested):
```c
/* chart.h: chart geometry and grays. Pure C, no InkView; host tested. */
#ifndef PBM_CHART_H
#define PBM_CHART_H

#include "state.h"

#define CHART_N_PALETTE 6

typedef struct {
    const char *label;   /* points into the widget */
    int color;           /* 0xRRGGBB gray */
    int index;           /* series or segment index (line style follows it) */
} chart_entry;

/* Gray for series/segment `index`: shade 0..15 -> shade * 0x111111 (cut to
 * 0..15) when shade >= 0, else palette[index % 6] =
 * {0x000000, 0xAAAAAA, 0x555555, 0xDDDDDD, 0x333333, 0x888888}. */
int chart_shade(int index, int shade);

/* y range of a line/bar widget: min/max when given, else the data of all
 * series. Bars: lo is raised to at most 0 / hi lowered to at least 0 when not
 * given (bars grow from 0). No data and no bounds: 0..1. lo > hi: swapped.
 * lo == hi: widened to lo-1..hi+1. */
void chart_range(const widget_t *w, float *lo, float *hi);

/* x of point i of n in a plot from x0, width w: 0 -> x0, n-1 -> x0+w-1;
 * n <= 1 -> x0 + w/2. */
int chart_x(int i, int n, int x0, int w);

/* y of v in a plot from y0, height h: hi -> y0, lo -> y0+h-1, clamped. */
int chart_y(float v, float lo, float hi, int y0, int h);

/* Bar of category k, series s: x and width inside x0..x0+w-1 with ncat
 * categories and nseries series side by side; about 1/5 of each category is
 * gap; width >= 1; bars never overlap or leave the plot. */
void chart_bar_x(int k, int s, int ncat, int nseries, int x0, int w, int *bx, int *bw);

/* Donut: ends[i] = cumulative share (0..1] at the end of segment i.
 * Returns n_segments, or 0 when the sum is <= 0 (nothing to draw). */
int chart_donut_prepare(const widget_t *w, float ends[PBM_MAX_SEGMENTS]);

/* Segment under the pixel at (dx, dy) from the centre (dy grows down):
 * angle measured clockwise from 12 o'clock; first i with angle/360 < ends[i],
 * else n-1. */
int chart_donut_index(int dx, int dy, const float *ends, int n);

/* Legend entries of a chart widget (none when w->legend is 0 or the kind is
 * not a chart): series labels (line, bar) or segment labels (donut), in order,
 * empty labels left out, at most max. Returns the count. */
int chart_legend(const widget_t *w, chart_entry *out, int max);

#endif
```

**`device/src/widgets.h`** (new; `widgets.c` includes `inkview.h`, the header does not):
```c
/* widgets.h: draws one widget into its cell (InkView). UI thread only. */
#ifndef PBM_WIDGETS_H
#define PBM_WIDGETS_H

#include "layout.h"
#include "state.h"

#define WIDGET_SHADOW 3   /* px of LGRAY drawn right of and below a cell, inside LAYOUT_GAP */

void widgets_init(void);    /* open the cell fonts */
void widgets_close(void);   /* close them */

/* Draw w into r: shadow, frame, badge, title, description, then the body by
 * kind (tile, line, bar, donut, placeholder). Touches only r grown by
 * WIDGET_SHADOW to the right and bottom. Does not push to the screen. */
void widget_draw(const widget_t *w, rect r);

#endif
```

**`device/src/ui.h`**: `ui_status` becomes this; the rest of the file is unchanged:
```c
typedef struct {
    conn_state conn;
    sync_mode mode;
    int poll_interval;    /* seconds, shown as "POLL 30s" */
    time_t last_ok_wall;  /* 0 = never */
    int stale;            /* 1: header drawn inverted with STALE */
    const char *err;      /* may be NULL or "" */
    int page;             /* index into st->pages; ui clamps it */
    int battery;          /* 0..100, -1 = unknown (not shown) */
    int charging;         /* 1: "CHG" instead of "BAT" */
} ui_status;
```

**`device/src/platform.h`**: add before `#endif`:
```c
/* Log the screen/panel values, SetPanelType(PANEL_DISABLED), log again; if a
 * framebuffer offset is left, iv_fullscreen() and log a third time. */
void plat_screen_init(void);
/* Disable the panel again if the firmware turned it back on. */
void plat_screen_check(const char *why);
/* percent 0..100 or -1 if out of range; charging 0/1. */
void plat_battery(int *percent, int *charging);
```

**Stubs:**
- `device/src/chart.c` = `/* chart.c: see chart.h. */\n#include "chart.h"\n`, owned by J-L from then on.
- `device/src/widgets.c` = `/* widgets.c: see widgets.h. */\n#include <inkview.h>\n#include "widgets.h"\n`, owned by J-W from then on.

**`device/CMakeLists.txt`** (step 0 is its only edit in this plan):
- line 42: `pbm_existing(LAYOUT_SOURCES ${SRC}/layout.c ${SRC}/chart.c)`
- lines 43-46: `APP_SOURCES` = `main.c ui.c widgets.c platform.c`
- line 73: `target_link_libraries(pbm_core PUBLIC ${PBM_CURL_LIBS} Threads::Threads m)` (`atan2f` in chart.c; the device app gets `-lm` through pbm_core)
- the comment at line 33: "see docs/plan-v2.md section 0"

After step 0, the host build stays broken until J-B (state.c), J-L (layout.c and its test) and J-A (ui.c) land. While a job works, it tests only its own files with the direct `cc` commands given in its section. Run `./build.sh host` at the end.

APIs confirmed in the pinned SDK (`/tmp/sdk-6.5/SDK-B288/usr/arm-obreey-linux-gnueabi/sysroot/usr/local/include/inkview.h` in the Docker image):
- `SetPanelType(int)`, `GetPanelType()`, `PANEL_DISABLED=0`, `PANEL_ENABLED=1<<1`, `PANEL_NO_FB_OFFSET=1<<3`, `PanelHeight()`, `PanelHeightFBOffset()`, `iv_fullscreen()`
- `GetOrientation()`, `GetCanvas()` → `icanvas{width,height,scanline,depth,clip*,addr}`
- `GetBatteryPower()`, `IsCharging()`
- `IV_KEY_LEFT 0x13`, `IV_KEY_RIGHT 0x14`, `IV_KEY_PREV 0x18`, `IV_KEY_NEXT 0x19`, `IV_KEY_PREV2 0x1c`, `IV_KEY_NEXT2 0x1d`
- `EVT_KEYPRESS 25`, `EVT_KEYRELEASE 26`, `EVT_KEYREPEAT 28`, `EVT_KEYPRESS_EXT 40..42`
- `DrawLine`, `DrawDashLine`, `SetClip`, plus `FillArea`, `DrawRect`, `DrawTextRect`, `StringWidth`, `FullUpdate` and `PartialUpdate` (already used by ui.c)

The charts need no other InkView call: the donut is drawn as horizontal `DrawLine` runs.

**E-ink and grays.**
- ui.c pushes only with `FullUpdate()` (ui.c:356) and `PartialUpdate()` (ui.c:359). It never uses `PartialUpdateBW` or `DynamicUpdate`, the black-and-white A2/DU modes that would turn gray into black or white. So the grays here (0x333333–0xDDDDDD, all multiples of 0x111111, which is exact on 16 levels) need no new update mode. **No job may switch to `PartialUpdateBW` or `DynamicUpdate`.**
- Grays left by partial updates ghost more than pure black and white. Keep the `full_refresh_every` counter (default 20). If chart ghosting shows on the device, set it to 10 in the config; no code change is needed.
- A page change or a layout change (spans or auto rows) does a FullUpdate.

## Jobs and order

| Job | Owns (only this job edits these) | Starts |
|---|---|---|
| **J-B device core** | step 0 files (above), then `device/src/state.{c,h}`, `device/tests/test_state.c`, `device/src/net.c` (one log line), `device/tools/hostcli.c`, `device/tests/integration.sh` | **first: step 0**, then B1–B6 |
| **J-L layout + chart math + CLAUDE.md** | `device/src/layout.{c,h}`, `device/src/chart.{c,h}`, `device/tests/test_layout.c`, `device/tests/test_chart.c` (new), `CLAUDE.md` | after step 0, in parallel |
| **J-W widget renderers** | `device/src/widgets.{c,h}` | after step 0, in parallel |
| **J-A device app** | `device/src/main.c`, `device/src/ui.{c,h}`, `device/src/platform.{c,h}`, `device/README.md`; runs the final checks | after step 0, in parallel; final checks after all jobs land |
| **J-C server + protocol** | `server/src/*`, `server/test/*`, `server/README.md`, `docs/protocol.md` | right away (needs only this plan) |

The header files written in step 0 are a contract: after step 0, a job changes one only after telling the lead, and the change is also made in this plan. `build.sh` and `Dockerfile` are not touched.

Dependencies:
- J-W calls chart.h functions, whose bodies J-L writes.
- J-A calls `widget_draw` (J-W) and `layout_flow` (J-L), and uses the parser (J-B).

Everything compiles against the step 0 headers, so all five jobs run at the same time. Only the final device build needs all of them.

## J-B. Device core: parser, helpers, tests (`device/`)

0. **Step 0:** write the files of section 0 exactly, and make the CMake edit.
1. **`state.c` `state_parse` (state.c:53-117):**
   - Root must be an object.
   - If `pages` is an array, parse pages.
   - Else, if `tiles` is an array, build one page `{id:"main", title:"", cols:0, rows:0}` with each tile as a `W_TILE` and `w = h = 1`.
   - Else return the error "missing 'pages' or 'tiles' array".
   - **Page:**
     - Skip non-objects and pages without an `id`.
     - `n_pages_total++`; store at most 8.
     - `cols`/`rows`: a number → `(int)`, below 0 → 0, above 8 → 8; anything else → 0.
     - Widgets: `calloc(min(cJSON_GetArraySize(widgets), PBM_MAX_WIDGETS), sizeof(widget_t))`. A missing `widgets` array gives an empty page.
   - **Widget:**
     - Skip non-objects and widgets without an `id`.
     - Count it in `n_widgets_total`; store at most 32.
     - Fill it with a new `static void parse_widget(widget_t*, const cJSON*)`. It reuses `copy_utf8`, `get_str` and `parse_status` (state.c:17-51) as they are.
   - **`parse_widget`, common fields:**
     - `type` missing → "tile"/`W_TILE`; "tile", "line", "bar" or "donut" → their kind; anything else → `W_OTHER`, keeping the string.
     - Strings: `id`, `title`, `value`, `unit`, `description`, `detail`, `updatedAt`.
     - `status`.
     - `w`/`h` through a new `static int span_of(const cJSON*)`: a number → `(int)valuedouble`, cut to 1..`PBM_MAX_SPAN`; anything else → 1.
     - `legend = cJSON_IsTrue(...)`.
   - **Line/bar** (`static void parse_series(widget_t*, const cJSON*, int keep_last)`):
     - The first 3 object entries of `series`.
     - `label`.
     - `shade` through `static int shade_of(const cJSON*)`: a number → `(int)`, cut to 0..15; anything else → -1.
     - `values`, numbers only:
       - Line (`keep_last=1`): count the numeric entries, skip the first `count-120`, store the rest.
       - Bar: store the first 24.
     - `min`/`max` only if they are numbers.
     - Bar `labels`: the first 24 entries; a non-string counts as "" so the indexes stay aligned. `n_labels` = number of entries kept.
   - **Donut:** the first 6 object entries of `segments`: `label`, `shade_of`, and `value` (a number ≥ 0, else 0).
   - Set `n_widgets_all`.
   - `state_free` frees each `pages[i].widgets`.
   - Out of memory part-way: free everything and return NULL with "out of memory".
2. **`widget_equal`** replaces `tile_equal` (state.c:127-133): `return memcmp(a, b, sizeof *a) == 0;`, with a comment pointing to the calloc rule in state.h.
3. **`state_find_page`** (strcmp over the stored pages; -1 for a NULL state or id) and **`page_step`** (`((cur+dir)%n+n)%n`; returns 0 when `n<=0`).
4. **Log lines:**
   - `net.c:121` → `LOGI("net: state v=%lld pages=%d widgets=%d", st->version, st->n_pages, st->n_widgets_all)`.
   - `hostcli.c:112`, and its header comment at hostcli.c:8 → `STATE v=<v> pages=<p> widgets=<w>`.
   - integration.sh only matches `' STATE '` and `' STATE v=12 '`, so those checks keep working.
5. **integration.sh:**
   - Keep case (f) (integration.sh:166, v1 `tiles`) unchanged; it is the v1-format check.
   - In case (a) (after integration.sh:89), add `grep -q ' STATE .* pages=2 '` on `a.out`. The demo has 2 pages; see J-C.
6. **test_state.c:**
   - Port the existing cases from `s->tiles[i]` to `s->pages[0].widgets[i]` with the v1 input. Also check that v1 gives `cols == rows == 0` and `w == h == 1`. Keep the UTF-8 truncation cases.
   - Add these cases:
     - (a) The protocol.md v2 example: tile, line, bar and donut with all fields. Check `cols`, `w`, `description`, `legend`, the series labels and values, `labels` and the segments.
     - (b) An unknown type → `W_OTHER` with `type` kept; a missing type → `W_TILE`.
     - (c) Both `pages` and `tiles` given → `pages` wins.
     - (d) A page without an id is skipped. The 9th page is counted in `n_pages_total` but not stored.
     - (e) 40 widgets on one page → 32 stored, `n_widgets_total` 40.
     - (f) Line:
       - `[1,"x",2,null,3]` → 3 values.
       - 130 values → the last 120, so `v[0]` is the 11th value.
       - 4 series → 3 kept.
       - `shade` 20 → 15, `shade` "x" → -1, no shade → -1.
       - `min`/`max` present and absent.
     - (g) Bar: 30 values → the first 24. `labels: ["a", 5, "c"]` → "a", "", "c" with `n_labels` 3.
     - (h) Donut: 7 segments → 6; a value of -5 → 0.
     - (i) Spans: missing → 1, 0 → 1, 2.7 → 2, 99 → 8, `"2"` (a string) → 1. Page `cols` missing → 0, `cols` -3 → 0, `rows` 99 → 8.
     - (j) `widget_equal` sees a changed point, `min`, `shade`, `legend`, `w` and `description`. Two parses of the same document are equal.
     - (k) `state_find_page` hit, miss and NULL.
     - (l) `page_step`: (0,3,-1)=2, (2,3,+1)=0, (0,1,±1)=0, (0,0,1)=0.
     - (m) Neither `pages` nor `tiles` → NULL with the error message.
7. **Check while the others work:**
   ```
   cd device/tests && cc -std=gnu99 -Wall -Wextra -fsanitize=address,undefined -g \
     -I../src -I../third_party -I. ../src/state.c ../third_party/cJSON.c test_state.c \
     -o "$TMPDIR/test_state" && "$TMPDIR/test_state"
   ```
   No warnings, and it passes. When all jobs have landed: `./build.sh host`, `PBM_SANITIZE=address` too, then integration.sh.

## J-L. Layout, chart math, CLAUDE.md (`device/`, root)

1. **`layout.c`:** replace `layout_grid` (layout.c:3-34) with `layout_flow`, as specified in layout.h.
   - If `n <= 0`, `!out` or `max <= 0`, return 0.
   - `C = cols > 0 ? min(cols, 4) : (n <= 12 ? 2 : 3)`.
   - `R = rows > 0 ? min(rows, 6) : 6`. Remember `auto_rows = rows <= 0`.
   - Grid pass, using `unsigned char occ[6][4]` and `int cell_r[24], cell_c[24], cell_w[24], cell_h[24]`, with `cursor = 0`. For i in 0..min(n, max, 24)-1:
     - `w = clamp(spans ? spans[i].w : 1, 1, C)`, `h = clamp(spans ? spans[i].h : 1, 1, R)`.
     - Scan `p = cursor .. R*C-1` with `r = p / C`, `c = p % C`. Take the first p where `c + w <= C`, `r + h <= R` and every cell is free.
     - None → stop. Otherwise mark the cells, store the position and set `cursor = p`.
   - `used` = the largest `r + h`.
   - If `auto_rows`, set `R = max(LAYOUT_MIN_ROWS, used)`; it is ≤ 6 by construction.
   - Pixels:
     - `aw = sw - 2*M`, `ah = sh - header_h - footer_h - 2*M`.
     - `cw = (aw - (C-1)*G)/C`, `ch = (ah - (R-1)*G)/R`. If either is ≤ 0, return 0.
     - `x = M + c*(cw+G)`, `w = w*cw + (w-1)*G`.
     - `y = header_h + M + r*(ch+G)`, `h = h*ch + (h-1)*G`.
   - Check the 1024 fit: rows=3 gives ch=280, so the last row ends at 976 = 1024-36-12; rows 4, 5 and 6 give 207, 163 and 134 px.
2. **`test_layout.c`:** rewrite on `layout_flow`. Keep `overlap`, `check_sane` and `count_cols` (test_layout.c:14-38).
   - Old behaviour, cols=0 and rows=0 with NULL spans:
     - n=0 → 0.
     - n=1 → 361×280 at (12,112).
     - n=6 → 2 columns of 361×280; `r[5]` ends at y=976.
     - n=12 → 2 columns, h=134.
     - n=13 → 3 columns.
     - n=18 → 18.
     - n=40 → 18 (3 columns × 6 rows).
   - Spans, cols=2:
     - `[2x1,1x1,1x1]` → r0 is 734 wide; r1 and r2 share row 1.
     - `[1x1,2x1,1x1]` → the third widget is at row 2, col 0 (the hole at row 0, col 1 stays; the flow does not move backwards).
     - `[1x2,1x1,1x1,1x1]` → r0.h = 572, r1 at (0,1), r2 at (1,1), r3 at (2,0).
   - Clamping:
     - `w=5` with cols=2 → full width.
     - `h=9` with auto rows → 6 rows, r0.h = 864.
     - `w=0` → 1.
     - cols=9 → 4 columns, cw=174.
   - Explicit rows: rows=2, cols=2, five 1x1 → 4 placed, h=426.
   - Overflow is a prefix: rows=3, cols=2:
     - `[1x1×5, 2x2]` → 5 placed.
     - `[1x1×5, 2x2, 1x1]` → 5 placed (the later 1x1 is not placed either).
   - `max` smaller than n: never writes past max (the guard test at test_layout.c:93-98).
   - Sweep: screens {758x1024, 1024x758, 600x800, 1072x1448, 300x400} × cols 0..5 × rows 0..7 × 50 span lists from an LCG (w, h in 0..5), n in 0..30. Every result passes `check_sane`, and `k <= min(n, 24)`.
   - Degenerate: 100x150 → 0; `out == NULL` → 0.
3. **`chart.c`:** implement chart.h. Include `<math.h>` for `atan2f`.
   - `chart_shade`: the table and `s*0x111111`.
   - `chart_range`: one loop over `series[s].v[0..n-1]`.
   - `chart_x` / `chart_y`: integer rounding with `+0.5f`. Guard `hi == lo` and `h <= 1`.
   - `chart_bar_x`:
     - `gx0 = x0 + k*w/ncat`, `gx1 = x0 + (k+1)*w/ncat`, `gw = gx1 - gx0`.
     - `gap = gw/5`; `bw = max(1, (gw - gap)/nseries)`; `bx = gx0 + gap/2 + s*bw`.
     - Cut so that `bx + bw <= gx1`.
   - `chart_donut_prepare` / `chart_donut_index`: `a = atan2f(dx, -dy)`; if `a < 0`, add `2π`; `f = a/(2π)`.
   - `chart_legend`: walk the series or segments, skipping `label[0] == 0`.
4. **`test_chart.c` (new; picked up by the CMake glob):**
   - `chart_shade`: palette indexes 0..7, shade 0 / 15 / 20 / -1.
   - `chart_range`:
     - min/max given;
     - the data range across 2 series;
     - equal values → ±1;
     - a bar with data 5..9 → 0..9, and -3..-1 → -3..0;
     - no data → 0..1;
     - min > max → swapped.
   - `chart_y`: lo → bottom, hi → top, above and below the range clamped.
   - `chart_x`: the two ends, and n=1 → the middle.
   - `chart_bar_x`: for ncat 1..24 × nseries 1..3 × w in {30, 300, 722}, bars stay inside, never overlap, and have width ≥ 1.
   - Donut:
     - `[1,1]`: (10,-10) → 0, (-10,10) → 1.
     - `[0,1]`: always 1.
     - `[1,1,2]`: 3 o'clock → 1, 11 o'clock → 2.
     - Sum 0 → prepare returns 0.
   - `chart_legend`: `legend=0` → 0; empty labels skipped; colors equal `chart_shade`; a tile → 0.
5. **Check while the others work:**
   ```
   cd device/tests && for t in layout chart; do cc -std=gnu99 -Wall -Wextra \
     -fsanitize=address,undefined -g -I../src -I. ../src/layout.c ../src/chart.c \
     test_$t.c -lm -o "$TMPDIR/test_$t" && "$TMPDIR/test_$t"; done
   ```
   chart.c includes state.h, but only for the types, so no state.c is needed.
6. **`CLAUDE.md`** (concise; edit these sections in place):
   - **Layout:** `src/widgets.c` (InkView renderers) and `src/chart.c` (pure chart math). The list of files that may include `inkview.h` becomes `main.c`, `ui.c`, `widgets.c`, `platform.c`. Add `chart` to the pure-C list.
   - **New section "Pages and widgets"**, 5–8 lines:
     - the document is `pages[]` → `widgets[]`, and protocol.md is the source of truth;
     - the grid, `cols`/`rows` and `w`/`h` rules in one line each;
     - the "+N more" rule;
     - v1 `tiles` is still accepted;
     - grays come from `chart_shade`; never use `PartialUpdateBW` or `DynamicUpdate`.
   - **New section "Adding a widget type"**, as a checklist:
     - Server: add the type to the `Widget` union and `orderedWidget` in `server/src/state.ts`, plus the demo and a test.
     - `docs/protocol.md`: its section.
     - Device: a `widget_kind` value and the parsing in `parse_widget` (state.c). `widget_equal` needs nothing (memcmp; keep the calloc rule). Add a renderer in widgets.c and its case in the `widget_draw` switch, and a test_state case.
   - **Device facts:**
     - Page keys: LEFT/PREV/PREV2 go back and RIGHT/NEXT/NEXT2 go forward, wrapping round. Refresh and Full redraw are in the menu only.
     - The battery appears in the header as "BAT 87%" / "CHG 87%".
     - The screen offset: the default firmware panel shifts the app framebuffer by 75 px (wrapping), and `SetPanelType(PANEL_DISABLED)` at init is the fix. Mark it "pending a device check" until the log lines confirm it.
   - **Done:** both direct-cc tests pass with no warnings; later `./build.sh host` passes.

## J-W. Widget renderers (`device/src/widgets.c`)

Move the cell drawing out of ui.c into widgets.c and add the charts. J-A deletes `tile_draw` from ui.c, so J-W must not rely on it.

- **Fonts and helpers:**
  - Copy `open_font`, `use_font` and `font_h` (ui.c:37-56) as statics. This duplication is deliberate: widgets.h must not expose `ifont`.
  - `widgets_init` opens `f_title` (bold 24), `f_val[4]` (bold 72/56/40/28, as in ui.c:19-20) and `f_r24` / `f_r20`. `widgets_close` closes them (the pattern of ui.c:75-85).
- **Colors:**
  - `#define GRAY(n) ((n) * 0x111111)` and `C_WARN 0xCCCCCC`.
  - Muted text = `0x555555`, or `0xAAAAAA` on a black (error) cell.
  - Shadow = `0xAAAAAA`.
- **`static int widget_frame(const widget_t*, rect r, int *fg)`**, which returns the y where the body starts:
  - Shadow: `FillArea(r.x+3, r.y+r.h, r.w, 3, 0xAAAAAA)` and `FillArea(r.x+r.w, r.y+3, 3, r.h, 0xAAAAAA)`.
  - Status styling, border, badge and title: from ui.c:178-216, unchanged.
  - Charts with `value[0]`: draw `value` + " " + `unit` in `f_title` right-aligned just left of the badge. The title gets the width that is left.
  - Description: if `description[0]` and `r.h >= 150`, one line of f_r20 in the muted color under the title row, with `DOTS`.
- **`tile_body`:** the value/unit/detail code from ui.c:218-275, with `vtop` = the returned body top.
- **Charts, shared pieces:**
  - **The cell, from top to bottom:** frame and title row, description, plot, bar labels row (bars with `n_labels`), legend row (`legend` with entries), detail row (`detail[0]`), PAD.
  - If the plot would be shorter than 40 px, drop the legend row; if it is still shorter than 24 px, draw no plot.
  - **Plot box:** `FillArea` WHITE over the plot area, inset by PAD. A 1 px `0xAAAAAA` frame. One `0xDDDDDD` `DrawDashLine` at the vertical middle as a light grid line. On every status the plot uses the normal palette on white.
  - **Legend row** (f_r20, dark text, `chart_legend`). Each entry is a 14×14 swatch, then 6 px, then the label, then 14 px:
    - bar and donut swatches: `FillArea` in the color plus a 1 px black `DrawRect`;
    - line swatches: a 20 px line sample in that series' style.
    - Stop at the first entry that does not fit.
- **`line_body`:**
  - Get the range with `chart_range`.
  - For series s, the color is `chart_shade(s, shade)`. Series 0 is 3 px wide; series 1 and 2 are 2 px; series 2 is dashed (`DrawDashLine`).
  - Segments run between `(chart_x(i), chart_y(v[i]))` points. Draw a line once per pixel of width, at y and y+1 (and y+2).
  - A series with n=1: a 6×6 `FillArea` dot. No series has any point: "no data" centred in muted f_r20.
- **`bar_body`:**
  - `ncat` = the largest `n` over the series.
  - The baseline is `chart_y(clamp(0, lo, hi))`.
  - Each bar is a `FillArea` from the baseline to `chart_y(v)` in `chart_shade(s, shade)`, with a 1 px black `DrawRect` when `bw >= 3`.
  - Labels row: each label centred in its category width with f_r20 and `DOTS`. Skipped when the category width is under 24 px.
- **`donut_body`:**
  - `R = min(pw, ph)/2 - 2` and `ri = R*3/5`, centred in the plot.
  - `n = chart_donut_prepare`. If it is 0, draw a 2 px `0xAAAAAA` ring and "no data".
  - Otherwise, for each y in -R..R, scan x in -R..R and keep the points with `ri² <= x²+y² <= R²`. Find each point's color with `chart_donut_index`, join neighbours of the same color into runs, and draw each run with one `DrawLine(x0,y,x1,y,color)`.
  - Centre: `value` + `unit`. Use the largest f_val that fits a width of `ri*8/5`, with the same fitting loop as tile_body.
- **`placeholder_body`:** "unsupported: <type>" in the muted color, f_r20, centred in the body.
- **`widget_draw`:** `widget_frame`, then a switch on `kind`.
- **Check:**
  - Docker Desktop must be running; if it is not, ask the lead to ask the user.
  - Compile only this file in the SDK image, in a build directory of your own, `build-arm-wip-W`:
    ```
    docker run --rm --platform linux/amd64 --user "$(id -u):$(id -g)" -v "$PWD":/project -w /project pbmonitor-sdk:6.5-SDK-B288 \
      sh -c 'cmake -DCMAKE_TOOLCHAIN_FILE=$PB_TOOLCHAIN -DCMAKE_BUILD_TYPE=Release -S . -B build-arm-wip-W && cmake --build build-arm-wip-W --target pbmonitor.app -- -k 2>&1 | grep -A3 widgets.c'
    ```
    Other files may fail while their jobs are running; only widgets.c must be clean.
  - Delete `build-arm-wip-W` afterwards.

## J-A. Device app: screen fix, battery, pages, ui (`device/`)

### Screen fix (platform.c/h, main.c)
- **`plat_screen_init()`:**
  1. Log `"screen before: %dx%d orient=%d panel type=%d height=%d fb_offset=%d canvas=%dx%d scanline=%d depth=%d"`, from `ScreenWidth`, `ScreenHeight`, `GetOrientation`, `GetPanelType`, `PanelHeight`, `PanelHeightFBOffset` and `GetCanvas()`. Check for a NULL canvas.
  2. Call `SetPanelType(PANEL_DISABLED)`, then log "screen after: …" with the same fields.
  3. If `PanelHeightFBOffset() != 0` or `ScreenHeight()` changed: `LOGW`, call `iv_fullscreen()`, and log again.
- **`plat_screen_check(why)`:** if `GetPanelType() != PANEL_DISABLED`, `LOGW("panel came back (%s), disabling")` and call `SetPanelType(PANEL_DISABLED)`.
- **main.c:**
  - `on_init` (main.c:210-262): call `plat_screen_init()` after the config log (main.c:231) and before `ui_init`/`render(1)` (main.c:244-245).
  - The EVT_SHOW/EVT_FOREGROUND branch (main.c:315-327) calls `plat_screen_check(...)` before `render(1)`.
  - `HEADER_TAP_Y` stays 100.

### Battery
- **`plat_battery(&pct, &chg)`:** `GetBatteryPower()`, clamped (outside 0..100 → -1), and `IsCharging() != 0`.
- **main.c:**
  - New statics `cur_batt = -1` and `cur_chg`.
  - `static int battery_poll(void)` returns 1 when either value changed. A charging change is logged at info, a percent change at debug.
  - Call it in `on_init` before `render(1)`, in SHOW/FOREGROUND before `render(1)`, and in `keep()` (main.c:179-191), where a change calls `render(0)`.
  - The heartbeat log (main.c:187) uses `cur_batt` / `cur_chg`.
- `render()` (main.c:61-73) fills `s.page`, `s.battery` and `s.charging`.

### Pages and keys (main.c)
- New statics `cur_page` and `cur_page_id[65]`.
- **New state taken** (main.c:155-160):
  - `idx = state_find_page(current, cur_page_id)`.
  - If it is < 0, clamp `cur_page` to `[0, n_pages-1]` (0 when there are no pages) and LOGI "page '%s' gone, showing %d".
  - Copy the id.
  - The LOGD at main.c:159 becomes `pages=%d widgets=%d`.
- **`static void page_turn(int dir)`:**
  - With no state or `n_pages <= 1`, LOGD and return.
  - Otherwise `page_step`, copy the id, `LOGI("page %d/%d '%s'")` and `render(0)`. ui sees the page change and does a FullUpdate.
- **`on_key`** (main.c:287-298):
  - Keep `LOGI("key %d (0x%x)")` on every key.
  - LEFT/PREV/PREV2 → `page_turn(-1)`; RIGHT/NEXT/NEXT2 → `page_turn(+1)`; return 1.
  - **Remove** PREV = refresh and NEXT = full redraw. Both stay in the menu (main.c:52-59).
- **`handler`** (main.c:300-343): a case for `EVT_KEYRELEASE`, `EVT_KEYREPEAT` and `EVT_KEYPRESS_EXT..EVT_KEYREPEAT_EXT` that does `LOGI("key ev=%d code=%d (0x%x)")` and returns 0. Only EVT_KEYPRESS acts.
- **README:**
  - the keys and the menu;
  - the panel is hidden, and the battery is in the header;
  - a short widgets and pages note that points to protocol.md;
  - the `full_refresh_every` ghosting tip.

### ui.c / ui.h
- **ui.h:** the step 0 `ui_status`. Update the ui_render comment: "FullUpdate on page or layout change".
- **Move out:**
  - Delete `tile_draw` (ui.c:174-276), `f_val`/`val_sizes` (ui.c:19-24), `C_WARN` and `PAD` (if they are no longer used).
  - Keep `f_hdr`, `f_title`, `f_r24` and `f_r20` for the header and footer.
  - `ui_init` calls `widgets_init()`; `ui_close` calls `widgets_close()`.
- **`ui_render`** (ui.c:280-372):
  - `none` initializer: `{ CONN_STARTING, MODE_POLL, 0, 0, 0, NULL, 0, -1, 0 }`.
  - **Page:** `pg = st && st->n_pages ? &st->pages[clamp(s->page, 0, n_pages-1)] : NULL`.
  - **Layout:**
    - Build `layout_span sp[PBM_MAX_WIDGETS]` from `pg->widgets[i].w/h`.
    - `shown = layout_flow(sw, sh, HDR_H, FTR_H, pg->cols, pg->rows, sp, pg->n_widgets, rects, LAYOUT_MAX_SHOWN)`.
    - `all = max(pg->n_widgets_total, pg->n_widgets)`; if `all > shown`, the footer says `"+%d more"`.
  - **Refresh state:**
    - `prev_tiles` → `static widget_t prev_w[LAYOUT_MAX_SHOWN]` (24 × about 3.2 KB = about 77 KB static).
    - Add `static rect prev_rects[LAYOUT_MAX_SHOWN]` and `static char prev_page_id[65]`.
    - `layout_changed` = the existing checks, or the page id differs, or `memcmp(prev_rects, rects, shown*sizeof(rect))` differs.
    - Changed widgets use `widget_equal`.
    - Each changed cell adds `rect` plus `WIDGET_SHADOW` to the right and bottom to the bbox (BBOX_ADD at ui.c:312-317).
    - Remember the widgets with `memcpy(&prev_w[i], &pg->widgets[i], sizeof(widget_t))`, which keeps memcmp valid.
  - **Page change = FullUpdate,** as before (a page id change counts as a layout change).
  - **Drawing:**
    - `ClearScreen`, the header, `widget_draw(&pg->widgets[i], rects[i])` for i < shown, the empty-page text ("No widgets" / "Waiting for data…") and the footer.
    - Push with **only** `FullUpdate`/`PartialUpdate`, as now.
- **Header** (ui.c:114-172; `HDR_H` stays 100):
  - Line 1 left: the page title; if it is empty, the dashboard title; if that is empty too, "pbmonitor".
  - Line 1 right: the connection label (unchanged).
  - Line 2 left: "Updated HH:MM:SS · err" in muted `0x555555` (`0xAAAAAA` when stale/inverted).
  - Line 2 right, f_r24 in fg: `"2/3   BAT 87%"`, or `"CHG 87%"` while charging. The page part is left out when `n_pages <= 1`, the battery part when battery < 0. Measure with `StringWidth`; the left text gets the rest. ASCII only.
  - Add the page indicator, the page title and the battery string to `header_key` (ui.c:146-149).
- **Done (J-A, as integrator, after J-B, J-L and J-W land):**
  - `./build.sh host` (also with `PBM_SANITIZE=address`);
  - `tests/integration.sh`;
  - `./build.sh device`: no warnings, ELF in `dist/`.
  - Until then, check ui.c, main.c and platform.c with the J-W docker command, using `build-arm-wip-A`.

## J-C. Server + protocol (`server/`, `docs/protocol.md`)

### Types (`state.ts:6-24`)
- `WidgetType = "tile" | "line" | "bar" | "donut"`.
- `WidgetBase { type; id; title; w?; h?; description?; status; detail?; updatedAt }`.
- `TileWidget` adds `value`, `unit?`.
- `Series { label?: string; values: number[]; shade?: number }`.
- `LineWidget` adds `value?`, `unit?`, `series: Series[]`, `min?`, `max?`, `legend?: boolean`.
- `BarWidget` = LineWidget's fields + `labels?: string[]`.
- `DonutWidget` adds `value?`, `unit?`, `segments: {label: string; value: number; shade?: number}[]`, `legend?`.
- `Widget` = the union.
- `Page { id; title; cols?; rows?; widgets }`.
- `State { version; updatedAt; title; pages }`.
- `WidgetPatch` = the `TilePatch` fields + `description?`, `w?`, `h?`, `type?`, `page?`, `series?`, `labels?`, `segments?`, `min?`, `max?`, `legend?`.

### Store (`state.ts:62-150`)
- **Constructor:** `pages?: {id, title, cols?, rows?}[]`; the default is `[{id: "main", title: ""}]`.
- **Data:** an ordered page map → an ordered widget map, plus a `widgetPage` index.
- **`update(patches)`:** one version bump at most, as today.
  - A new id goes to `patch.page ?? the first page`. An unknown page is created with title = its id.
  - `type` and `page` are only used at creation (default type "tile").
- **Normalize to the device limits on the server:**
  - `w` → an integer in 1..4, `h` → an integer in 1..6;
  - at most 3 series;
  - line: the last 120 finite numbers; bar: the first 24 values and labels;
  - at most 6 segments, values ≥ 0;
  - `shade` → an integer in 0..15.
  - Empty `description`/`detail`/`unit` → deleted, as now.
- **Change detection:** compare `JSON.stringify(orderedWidget(x))` of the old and new widget, without `updatedAt`. This replaces the field list at state.ts:129-131.
- **`orderedTile` (state.ts:41-49) → `orderedWidget`.** The key order is fixed: type, id, title, w, h, value, unit, description, series, labels, segments, min, max, legend, status, detail, updatedAt. Undefined keys are left out.
- **Output:** pages with `cols`/`rows` only when set. Empty pages are output with `widgets: []`.
- Rename `hasTile`/`getTile` to `hasWidget`/`getWidget`; `setTile` stays.

### Demo (`demo.ts`)
- Export `DEMO_PAGES = [{id: "overview", title: "Overview", cols: 2}, {id: "trends", title: "Trends", cols: 2}]`.
- **overview:** the 6 existing tiles (demo.ts:59-84) with `page: "overview"`. Add descriptions to `cpu` ("all cores") and `uptime` ("since server start").
- **trends** (3 auto rows of 280 px):
  - `cpu_hist`: line, `w: 2`. Series "CPU" (the last 60 CPU %) and "RAM" (the last 60 RAM %). `min: 0`, `max: 100`, `value` = the current CPU, `unit: "%"`, `legend: true`, `description: "last 60 samples"`, status = the CPU status.
  - `disk_use`: donut. Segments `used: disk` and `free: 100-disk`. `value` = disk, `unit: "%"`, `legend: true`, status = the disk status.
  - `requests`: bar. `labels` = the last 6 ticks as "-5" … "-1", "now". Series "ok" (simulated 80–150) and "errors" (0–8, `shade: 0`); give "ok" `shade: 10`. `min: 0`, `legend: true`, `description: "per demo tick"`, status warn when errors > 5.
  - `ram_hist`: line, `w: 2`. One series "RAM GB", `min 0`, `max 16`, `unit "GB"`, no legend.
- Keep the histories in `DemoSource`. Values pass through `rng`, so the tests stay deterministic.
- `index.ts:10`: `new Store({ title: config.title, pages: DEMO_PAGES })`.

### POST /api/tiles/:id (server.ts:64-83, 147-169)
- **`parseTilePatch`** also accepts:
  - `description` (a string, as for detail);
  - `w`/`h` (integers ≥ 1);
  - `page` (must match `TILE_ID_RE`);
  - `type` (one of the 4 types);
  - `series` (an array of `{label?, values: number[], shade?}`);
  - `labels` (strings);
  - `segments` (an array of `{label, value}`);
  - `min`/`max` (numbers);
  - `legend` (a boolean).
- Wrong shapes → 400 with a message. The Store normalizes the limits.
- The body limit stays 16 KB (server.ts:12).
- `handleSetTile` uses `hasWidget`/`getWidget`; the answer stays `{version, tile}`.

### Tests
- **state.test.ts:**
  - Port the existing tests to `pages`.
  - Add:
    - the default page "main";
    - a new widget with `page` creates that page, in order;
    - `w: 9` → 4 and `h: 0` → 1;
    - line values are cut to the last 120 and bar values to the first 24;
    - 4 series → 3 and 7 segments → 6;
    - equal chart data does not bump the version, and one changed point does;
    - the key order of `orderedWidget`;
    - the demo gives 2 pages with the expected widget ids and types; `series[].values` are numbers, at most 60; `tiles` is absent.
- **http.test.ts:**
  - Port `body.tiles` → `body.pages[0].widgets` (lines 29-32, 53, 122).
  - Add:
    - POST `{page: "p2", value: "1"}` → 201, and `GET /api/state` has page `p2`;
    - `page: "bad id!"` → 400;
    - POST `type: "donut"` with segments → 201, and they come back;
    - `series: "x"` → 400.
- **helpers.ts:** the harness stays on the default page.

### Docs
- **protocol.md:**
  - Rewrite "Data model" (protocol.md:13) with the summary example, a page-fields table and a widget-fields table.
  - Add "Layout" (the grid and flow rules from section 0).
  - Add "Widget types": tile, line, bar and donut, with the shade palette, legend and description, the placeholder rule and the names kept for later.
  - Add a "v1 (`tiles`)" note and the device limits (8 pages, 32 widgets per page, at most 24 shown, 3 series, 120 line points, 24 bars, 6 segments).
  - Update the POST section (protocol.md:119): the new fields and the demo widget ids.
- **server/README:** update the examples, including one curl POST of a line chart.
- **Done:** `npm test`, `npm run build` and `npm run typecheck` pass.

## Risks
- **Panel API:**
  - It is not confirmed on the device that the default panel causes the 75 px offset, or that `PANEL_DISABLED` clears it. The log lines settle it.
  - If the offset stays, the code tries `iv_fullscreen()`. The next candidate after that is `SetPanelType(PANEL_NO_FB_OFFSET)`.
  - Take a screenshot after the fix.
- **Keys:** the PB627 may send PREV/NEXT, LEFT/RIGHT, or `*_EXT`/release events. Every event is logged.
- **Battery:** `IsCharging()` may report USB power rather than charging. Each change costs one header partial update.
- **Grays and update modes:**
  - It is assumed from InkView's naming that `PartialUpdate` uses a gray waveform. This was not confirmed from the SDK source here.
  - If chart grays look black and white after a partial update but correct after a full one, use `full_refresh_every` as the stopgap. Then check `inkview.h` in the image for a gray partial mode.
  - Ghosting with grays is stronger; tune with `full_refresh_every`.
- **Memory:**
  - A `widget_t` is about 3.2 KB. A worst-case state of 8×32 widgets is about 820 KB, and up to 3 states can be alive at once (about 2.5 MB). The device has 512 MB.
  - Allocation is per page size, so the demo uses about 40 KB. ui.c's static `prev_w` is about 77 KB.
- **memcmp equality:** it is only valid while every widget comes from calloc and is copied with memcpy. Struct assignment may leave padding bytes different, which causes only extra redraws, never missed ones. Both J-B and J-A follow the rule.
- **Donut speed:** about 30k `atan2f` calls for R=100, plus a few hundred `DrawLine` runs. This is expected to take well under 50 ms on the device's ARM CPU (not measured).
- **libm:** it is assumed to be in the SDK sysroot, as in every glibc sysroot. The step 0 CMake change surfaces a missing libm at the device link.
- **Holes in the flow:** an author who mixes 2-wide and 1-wide widgets can leave holes. This is documented, and the layout tests show it. A later `dense` page flag could fill holes, at the cost of order.
- **Auto rows:** adding a widget can change every row's height, which is a layout change and costs one full refresh.
- **Small cells** (4 columns × 6 rows, 174×134 px): the description is skipped under 150 px, the legend is dropped when the plot is under 40 px, and the tile value falls back to the 28 px font.
- **Compatibility:** an old device binary against the new server shows an error until it is updated.

## Final verification (after all jobs; J-A runs 2–4)
1. `cd server && npm test && npm run build && npm run typecheck`
2. `cd device && ./build.sh host`: all ctest pass (test_state, test_layout, test_chart, test_config, test_sse), no warnings. Run it again with `PBM_SANITIZE=address`.
3. `device/tests/integration.sh`: a–f pass, and a shows `pages=2`.
4. `cd device && ./build.sh device`: no compiler warnings, ELF in `dist/`. Docker Desktop must be running; the user starts it.
5. On the device (the user):
   - the screen starts at y=0 with no wrap (screenshot);
   - the log has the `screen before/after` lines;
   - left/right turn pages with wrap-round, and the page stays across SSE updates and Full redraw;
   - the battery shows, and CHG appears on USB;
   - Trends shows the 2-wide line with a legend, the donut with its centre value, and the grouped bars with labels;
   - grays are visible and the plot areas are clean after partial updates;
   - send back the key-code log lines.

## Not confirmed from the code
- The panel default and its offset at run time; whether `iv_fullscreen()` does anything on fw 6.5.
- The real key codes on the PB627, and how `IsCharging` behaves.
- The waveform `PartialUpdate` uses for grays. The SDK headers are only inside the Docker image, which I could not read in this session.
- libm in the sysroot, the donut's speed, and how 2–3 px `DrawLine` and `DrawDashLine` look on gray.
- `index.ts:10` and the http.test.ts line numbers come from the earlier plan; I did not re-check them.
