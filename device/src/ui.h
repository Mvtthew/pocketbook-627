/* ui.h: dashboard rendering (InkView). Call from the UI thread only. */
#ifndef PBM_UI_H
#define PBM_UI_H

#include <time.h>
#include "config.h"
#include "state.h"
#include "layout.h"   /* rect */
#include "replay.h"
#include "shared.h"   /* conn_state */

/* The header: one line, incl. the 2 px rule at the bottom. Content starts
 * below it; a tap above it opens the menu. */
#define UI_HEADER_H 48

typedef struct {
    conn_state conn;
    int poll_interval;    /* the shown page's period in seconds, shown as "POLL 5m" */
    time_t last_ok_wall;  /* last good exchange for the shown page, 0 = never */
    time_t changed_wall;  /* "Updated": the shown page's last change, 0 = not yet */
    int stale;            /* 1: header drawn inverted with STALE */
    const char *err;      /* may be NULL or "" */
    int page;             /* index into st->pages; ui clamps it */
    int battery;          /* 0..100, -1 = unknown (not shown); a change below
                             UI_BATT_STEP alone pushes nothing, it rides along */
    int charging;         /* 1: "CHG" instead of "BAT" */
} ui_status;

/* Open fonts and reset the refresh state. Keeps cfg->full_refresh_every. */
void ui_init(const pbm_config *cfg);

/* Draw the whole frame into the buffer and push it: FullUpdate on the first
 * frame, force_full, a page or layout change (shown widgets, their ids or
 * rects) or every full_refresh_every partial pushes; else one PartialUpdate
 * of the bounding box of the changed widgets / header / footer; nothing
 * changed: no update at all. The battery alone changes the header only on a
 * ui_batt_redraw_due step; a map widget whose src changed but still shows
 * the cached image waits for the new image. st may be NULL (no data yet). */
void ui_render(const dash_state *st, const ui_status *s, int force_full);

/* Replay (protocol.md *Replay* under `map`). The shown map: the copy of
 * the img_main map widget drawn as the cached image in the last pushed
 * frame (*w, valid until the next ui_render) and its cell rect. Returns 0
 * when no such map is on the screen. w may be NULL. */
int ui_image_rect(const widget_t **w, rect *out);
/* Draw replay frame i of r over the shown map and push the changed box
 * with one gray PartialUpdate (none when nothing changed). A message box
 * still on the screen is pushed along; frame 0 of a map with a badge
 * pushes the whole image (the frame has no badge). */
void ui_replay_frame(const pbm_replay *r, int i);
/* A white box with a black border and msg (24 px) centred low on the shown
 * map, pushed with a PartialUpdate. Every message uses the same box, so a
 * new one covers the old. */
void ui_replay_message(const char *msg);
/* The replay is over: forget the message box (the caller redraws). */
void ui_replay_reset(void);

/* Close fonts. */
void ui_close(void);

#endif
