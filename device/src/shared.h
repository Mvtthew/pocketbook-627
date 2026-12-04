/* shared.h: handoff between the network worker and the UI thread.
 * No InkView. All fields are protected by `mu`.
 *
 * Worker -> UI: on every change the worker bumps `seq` and broadcasts `cv`.
 *   `pending` is a new state the UI has not taken yet: the UI takes it by
 *   setting `pending = NULL` under the lock and then owns it (state_free).
 *   If the UI does not take it in time, the worker frees it on the next
 *   publish. `last_ok_*` are refreshed on every successful exchange
 *   (200, 304, SSE bytes) without a `seq` bump; read them when you redraw.
 *   img_pending a downloaded map image (image worker), taken like `pending`:
 *            set it to NULL under the lock and own it (img_free). A newer
 *            one replaces (and frees) one not taken yet.
 *   img_err  the last image download error, "" when ok; set with a `seq`
 *            bump when the text changes.
 * Worker -> image worker (set in publish(), with a broadcast):
 *   img_want the `src` of state_find_image() of the newest state, "" = none;
 *   img_want_w/h its width/height. Copies: the state belongs to the UI.
 * UI -> worker: set the field under the lock, then pthread_cond_broadcast.
 *   stop     ask the worker to end (net_stop does this).
 *   force    refresh now: poll immediately / reconnect SSE without backoff.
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
#include "state.h"

typedef enum { CONN_STARTING, CONN_WAIT_NET, CONN_CONNECTING, CONN_LIVE, CONN_RETRY, CONN_STOPPED } conn_state;

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    /* worker -> UI */
    dash_state *pending;
    conn_state conn;
    char err[128];
    time_t last_ok_wall;
    double last_ok_mono;
    unsigned seq;
    pbm_image *img_pending;
    char img_err[128];
    /* worker -> image worker */
    char img_want[256];
    int img_want_w, img_want_h;
    /* UI -> worker */
    int stop, force, net_ok, need_net;
    unsigned net_gen;
} shared_t;

/* Zero everything, init mu/cv (cv uses CLOCK_MONOTONIC where the platform
 * allows it), conn = CONN_STARTING, net_ok = net_ok_initial. */
void shared_init(shared_t *sh, int net_ok_initial);

/* Free `pending` and `img_pending` and destroy mu/cv. Call after net_stop. */
void shared_destroy(shared_t *sh);

/* Seconds from CLOCK_BOOTTIME if defined, else CLOCK_MONOTONIC. */
double mono_now(void);

/* With `mu` held: wait on `cv` for at most `secs` seconds (wakes early on
 * any broadcast). Returns 0 on wake-up, 1 on time-out. */
int shared_timedwait(shared_t *sh, double secs);

/* "STARTING", "WAIT_NET", "CONNECTING", "LIVE", "RETRY", "STOPPED". */
const char *conn_state_name(conn_state c);

#endif
