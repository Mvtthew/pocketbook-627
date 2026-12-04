/* uipolicy.h: pure decisions of the UI thread (main.c, ui.c). No InkView,
 * so they build and are tested on the host. */
#ifndef PBM_UIPOLICY_H
#define PBM_UIPOLICY_H

#include <stddef.h>
#include <time.h>

#include "shared.h"
#include "state.h"

#define UI_TICK_FAST_MS 500    /* something is happening */
#define UI_TICK_IDLE_MS 5000   /* nothing is */
#define UI_BATT_STEP    5      /* percent */

/* 1 when the battery shown in the header (shown_pct/shown_chg) must be
 * redrawn for the reading pct/chg: the charging flag changed, the value
 * became known or unknown (-1), or it moved by UI_BATT_STEP or more.
 * Smaller moves ride along with other redraws. */
int ui_batt_redraw_due(int shown_pct, int shown_chg, int pct, int chg);

/* The tick period: UI_TICK_FAST_MS before fast_until (mono seconds), else
 * UI_TICK_IDLE_MS. */
int ui_tick_ms(double now, double fast_until);

/* A period in seconds for the header: "90s", "5m", "15m", "1h", "36h".
 * Minutes or hours only when they are whole. */
void ui_period_label(int sec, char *buf, size_t n);

/* 1 when page b shows something else than page a: title, grid, widget
 * counts or any widget (widget_equal). refresh_sec is not content. */
int ui_page_content_changed(const page_t *a, const page_t *b);

/* "Updated" time per page (protocol.md: the shown page's last change).
 * For each page of nw: the time of the page with the same id in old
 * (old_t, parallel to old->pages) when its content is the same, else now.
 * old may be NULL (everything is new). Writes nw->n_pages entries. */
void ui_page_times(const dash_state *old, const time_t *old_t, const dash_state *nw,
                   time_t *new_t, time_t now);

/* ---- deep idle (cfg deep_idle) ---------------------------------------- */

#define UI_DEEP_LEAD_SEC      15.0  /* wake this long before the page is due (reconnect ~6 s) */
#define UI_DEEP_MIN_SLEEP_SEC 30.0  /* shorter sleeps are not worth a reconnect */
#define UI_DEEP_SETTLE_SEC    3.0   /* after a screen update, before Wi-Fi goes off */
#define UI_DEEP_MAX_FAILS     2     /* failed wake reconnects in a row that turn deep idle off */

typedef struct {
    int enabled;          /* cfg deep_idle, and not turned off for the session */
    int period;           /* the shown page's poll period (config_page_period) */
    int min_period;       /* cfg deep_idle_min_sec */
    int worker_waiting;   /* the worker waits for the shown page's due time:
                           * last poll ok, no backoff, not waiting for Wi-Fi */
    double due;           /* that due time (mono_now seconds, BOOTTIME) */
    int img_busy;         /* a map image download running or on its way */
    int ui_busy;          /* menu open, app in background, fast ticks, untaken state */
    double since_render;  /* seconds since the last screen update */
    double now;           /* mono_now() */
} ui_deep_in;

/* Deep idle decision. Returns the hard-timer period in ms (> 0) when deep
 * idle should start now: the wake is UI_DEEP_LEAD_SEC before `due`, and the
 * sleep must be at least UI_DEEP_MIN_SLEEP_SEC. Returns 0 otherwise, with
 * a short reason in *why (may be NULL; "" when it returns > 0). */
int ui_deep_idle_ms(const ui_deep_in *in, const char **why);

/* Account a reconnect after a deep-idle wake: ok resets *fails, a failure
 * adds one. Returns 1 when deep idle must be turned off for the session
 * (UI_DEEP_MAX_FAILS failures in a row). */
int ui_deep_reconnect_done(int *fails, int ok);

/* The conn state to show in the header for the worker's `worker` while
 * `shown` is on the screen. While *hide is set (a deep-idle wake: Wi-Fi is
 * off on purpose and is being reconnected), CONN_WAIT_NET is not shown:
 * `shown` is returned. Any other worker state clears *hide and is returned.
 * Clear *hide yourself when the reconnect failed, so WAIT_NET shows. */
conn_state ui_conn_shown(conn_state worker, conn_state shown, int *hide);

#define UI_HEARTBEAT_SEC 600.0   /* heartbeat log line, by BOOTTIME */

/* 1 when the heartbeat is due at `now` (mono_now, BOOTTIME): at least
 * UI_HEARTBEAT_SEC after *last; then *last = now. */
int ui_heartbeat_due(double now, double *last);

#endif
