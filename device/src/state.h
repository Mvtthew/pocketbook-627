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
#define PBM_MAX_FACTS     6    /* weather: the first 6 facts with a label are kept */
#define PBM_IMG_MAX_SIDE  1024 /* map: width, height 1..1024 */
#define PBM_IMG_MAX_BYTES 786432 /* map: width * height at most this */
#define PBM_REPLAY_FRAME_MS_DEFAULT 1000 /* map replayFrameMs: missing/0/not an integer */
#define PBM_REPLAY_FRAME_MS_MIN     250
#define PBM_REPLAY_FRAME_MS_MAX     5000
#define PBM_REPLAY_HOLD_MS_DEFAULT  2000 /* map replayHoldMs: missing/not an integer */
#define PBM_REPLAY_HOLD_MS_MIN      0
#define PBM_REPLAY_HOLD_MS_MAX      10000

typedef enum { ST_UNKNOWN, ST_OK, ST_WARN, ST_ERROR } tile_status;
typedef enum { W_OTHER, W_TILE, W_LINE, W_BAR, W_DONUT, W_WEATHER, W_MAP } widget_kind;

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

typedef struct {
    char label[32], value[32];       /* weather fact; label never empty */
} fact_t;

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
    /* weather: series[0] only (first PBM_MAX_BARS values), labels, marks */
    char icon[16];                   /* "" = no icon */
    int night;                       /* 1 = moon instead of sun */
    char condition[64];
    int n_facts;    fact_t facts[PBM_MAX_FACTS];
    int now;                         /* index into series[0], -1 = none */
    int n_marks;    char marks[PBM_MAX_BARS][16];            /* "" draws nothing */
    /* map */
    char src[256];                   /* "/..." or "" (missing, invalid, > 255 bytes) */
    int img_w, img_h;                /* 0..PBM_IMG_MAX_SIDE+1; 0 = missing, MAX+1 = too large */
    int img_main;                    /* 1 on the widget state_find_image_on_page returns for its page */
    char img_owner[130];             /* img_main only: "<page id>/<widget id>", else "" */
    char replay_src[256];            /* replaySrc: "/..." or "" (same rule as src) */
    int replay_frame_ms;             /* map: replayFrameMs, 250..5000 (default 1000); 0 on other kinds */
    int replay_hold_ms;              /* map: replayHoldMs, 0..10000 (default 2000); 0 on other kinds */
} widget_t;

typedef struct {
    char id[65], title[128];
    int cols, rows;                  /* grid; 0 = auto (layout_flow) */
    int refresh_sec;                 /* refreshSec cut to 1..86400; 0 = missing/invalid/<= 0 (v1 too) */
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
/* Page to show after a new state: the index of page id if it is there, else
 * cur clamped to 0..n_pages-1; 0 when s is NULL or has no pages. */
int page_follow(const dash_state *s, const char *id, int cur);

/* The map widget whose image is downloaded: the first W_MAP, in page and
 * widget order, with src[0] and img_dims_ok(img_w, img_h). NULL if none or
 * s is NULL. Points into s. */
const widget_t *state_find_image(const dash_state *s);

/* The same rule on page `page` only: its first W_MAP with src[0] and
 * img_dims_ok. NULL if none, s is NULL or page is out of range. Points into
 * s. Does not look at img_main. */
const widget_t *state_find_image_on_page(const dash_state *s, int page);

#endif
