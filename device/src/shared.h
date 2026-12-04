/* shared.h: handoff between the network worker and the UI thread.
 * No InkView. All fields are protected by `mu`.
 *
 * Worker -> UI: on every change the worker bumps `seq` and broadcasts `cv`.
 *   `pending` is a new state the UI has not taken yet: the UI takes it by
 *   setting `pending = NULL` under the lock and then owns it (state_free).
 *   If the UI does not take it in time, the worker frees it on the next
 *   publish. A 304, or a 200 with the same `version` as the last published
 *   state, publishes nothing.
 *   pending_page  id of the page the pending state was fetched for
 *            (`?page=`), "" = none (the first fetch, before a page is shown).
 *   pending_page_changed  1 when that page's ETag differs from the one the
 *            worker held for it (the server says the page changed, or there
 *            was no tag for it yet), 0 when only other pages or the version
 *            changed. Set with `pending`; for a precise answer compare the
 *            shown page's widgets (widget_equal) of the old and new state.
 *   last_ok_wall/mono  the last successful exchange (200 or 304) for the
 *            shown page: refreshed without a `seq` bump, and set from the
 *            worker's per-page table when the shown page changes (0 = never
 *            for that page). Read them when you redraw.
 *   img_pending a downloaded map image (image worker), taken like `pending`:
 *            set it to NULL under the lock and own it (img_free). A newer
 *            one replaces (and frees) one not taken yet.
 *   img_err  the last image download error, "" when ok; set with a `seq`
 *            bump when the text changes.
 *   wait_due the mono_now() time (BOOTTIME) the worker waits for to poll the
 *            shown page again, while it waits for it after a good poll; 0
 *            while it fetches, backs off after an error or waits for Wi-Fi.
 *            No seq bump: the UI reads it for deep idle (uipolicy.h).
 *   img_busy 1 while the image worker downloads.
 *   rep_pending a downloaded replay strip (image worker) for rep_want,
 *            handed over with a `seq` bump. Take it with shared_replay_take
 *            (the UI then owns it: replay_free). Only ever set while
 *            rep_want still names its src: a strip that arrives after a
 *            cancel or page change is dropped by the worker.
 *   rep_err  why the last requested strip failed, "" = none. Set with a
 *            `seq` bump, and the worker clears rep_want at the same time
 *            (no retry: the user taps again). Take it with
 *            shared_replay_take. A cancelled download sets no error.
 *   rep_busy 1 while the image worker downloads a strip (count it like
 *            img_busy for deep idle).
 * UI -> worker and image worker: set the field under the lock, then
 * pthread_cond_broadcast (shared_show_page does both).
 *   shown_page  id of the page on the screen, "" = none yet. The worker
 *            polls `GET /api/state?page=<id>` for it only.
 *   page_gen bumped when shown_page changes: the worker wakes and fetches at
 *            once if that page's last 200/304 is at least one period old.
 *   img_want the `src` of state_find_image_on_page() of the shown page, "" =
 *            none: the image worker downloads it when it differs from the
 *            image it has; "" keeps the image and downloads nothing.
 *   img_want_w/h its width/height. Copies: the state belongs to the UI.
 *   img_want_owner that widget's img_owner ("<page id>/<widget id>"),
 *            copied into the downloaded pbm_image.owner.
 *   rep_want the replay_src of the shown page's map the UI wants a strip
 *            for, "" = none; rep_w/rep_h its width/height (copies).
 *            rep_gen is bumped by every request. Use the helpers:
 *            shared_replay_request sets them, shared_replay_cancel and
 *            shared_replay_take (on a result) clear rep_want, and
 *            shared_show_page clears all of it when the shown page changes.
 *            The worker fetches when rep_want is set and rep_gen is new to
 *            it, before any map image (the user waits), and aborts the
 *            download as soon as rep_want no longer names the src it
 *            fetches. It does not check whether the UI already holds that
 *            strip: the UI asks only when it does not.
 *   stop     ask the worker to end (net_stop does this).
 *   force    refresh now: poll immediately without backoff.
 *            The worker clears it when it acts on it.
 *   net_ok   Wi-Fi is up; while 0 the worker waits in CONN_WAIT_NET.
 *   need_net set by the worker when it needs the UI to (re)check Wi-Fi;
 *            the UI clears it when it has.
 *   net_gen  bump when the network came back / changed, so the worker
 *            reloads its resolver (res_init). */
#ifndef PBM_SHARED_H
#define PBM_SHARED_H

#include <pthread.h>
#include <time.h>

#include "image.h"
#include "replay.h"
#include "state.h"

typedef enum { CONN_STARTING, CONN_WAIT_NET, CONN_CONNECTING, CONN_LIVE, CONN_RETRY, CONN_STOPPED } conn_state;

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    /* worker -> UI */
    dash_state *pending;
    conn_state conn;
    char err[128];
    char pending_page[65];
    int pending_page_changed;
    time_t last_ok_wall;
    double last_ok_mono;
    unsigned seq;
    pbm_image *img_pending;
    char img_err[128];
    double wait_due;
    int img_busy;
    pbm_replay *rep_pending;
    char rep_err[128];
    int rep_busy;
    /* UI -> worker / image worker */
    char shown_page[65];
    unsigned page_gen;
    char img_want[256];
    char img_want_owner[130];
    int img_want_w, img_want_h;
    char rep_want[256];
    int rep_w, rep_h;
    unsigned rep_gen;
    int stop, force, net_ok, need_net;
    unsigned net_gen;
} shared_t;

/* Zero everything, init mu/cv (cv uses CLOCK_MONOTONIC where the platform
 * allows it), conn = CONN_STARTING, net_ok = net_ok_initial. */
void shared_init(shared_t *sh, int net_ok_initial);

/* Free `pending`, `img_pending` and `rep_pending` and destroy mu/cv. Call after net_stop. */
void shared_destroy(shared_t *sh);

/* UI: page `page` of `st` is now shown (call after a page turn and after
 * taking a state). Under the lock: sets shown_page (bumping page_gen when
 * the id changed) and img_want/_owner/_w/_h from state_find_image_on_page, then
 * broadcasts if anything changed. When shown_page changes, the replay is
 * cancelled as by shared_replay_cancel (a running download is aborted).
 * st NULL or page out of range: shown_page and img_want are cleared.
 * Returns 1 when shown_page changed. */
int shared_show_page(shared_t *sh, const dash_state *st, int page);

/* UI, on a tap: ask the image worker for the replay strip of map widget
 * `mw` (the shown page's state_find_image_on_page, with replay_src set).
 * Under the lock: rep_want = mw->replay_src, rep_w/h = mw->img_w/h,
 * rep_gen++, rep_err cleared, an untaken rep_pending dropped; broadcasts.
 * Call it only when the UI does not already hold a strip with that src.
 * Returns 0, or -1 (nothing changed) when mw is NULL or has no replay_src. */
int shared_replay_request(shared_t *sh, const widget_t *mw);

/* UI: stop wanting a strip (the LOADING timeout, or any other reason).
 * Clears rep_want and rep_err, drops an untaken rep_pending, broadcasts:
 * a running download is aborted within about a second, and its result (if
 * it still finishes) is dropped. */
void shared_replay_cancel(shared_t *sh);

/* UI, on a `seq` change: pick up the replay result. Under the lock:
 *   1  a strip: *out is set (the UI owns it, replay_free) and rep_want is
 *      cleared (the request is done);
 *  -1  the download failed: the reason is copied into err ("" if err is
 *      NULL) and rep_err is cleared (rep_want was already cleared);
 *   0  nothing yet (or nothing requested); *out = NULL.
 * *busy (may be NULL) gets rep_busy. */
int shared_replay_take(shared_t *sh, pbm_replay **out, char *err, size_t errn, int *busy);

/* Seconds from CLOCK_BOOTTIME if defined, else CLOCK_MONOTONIC. */
double mono_now(void);

/* With `mu` held: wait on `cv` for at most `secs` seconds (wakes early on
 * any broadcast). Returns 0 on wake-up, 1 on time-out. */
int shared_timedwait(shared_t *sh, double secs);

/* "STARTING", "WAIT_NET", "CONNECTING", "LIVE", "RETRY", "STOPPED". */
const char *conn_state_name(conn_state c);

#endif
