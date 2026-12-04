/* ui.h: dashboard rendering (InkView). Call from the UI thread only. */
#ifndef PBM_UI_H
#define PBM_UI_H

#include <time.h>
#include "config.h"
#include "state.h"
#include "shared.h"   /* conn_state */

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

/* Open fonts and reset the refresh state. Keeps cfg->full_refresh_every. */
void ui_init(const pbm_config *cfg);

/* Draw the whole frame into the buffer and push it: FullUpdate on the first
 * frame, force_full, a page or layout change (shown widgets, their ids or
 * rects) or every full_refresh_every partial pushes; else one PartialUpdate
 * of the bounding box of the changed widgets / header / footer; nothing
 * changed: no update at all. st may be NULL (no data yet). */
void ui_render(const dash_state *st, const ui_status *s, int force_full);

/* Close fonts. */
void ui_close(void);

#endif
