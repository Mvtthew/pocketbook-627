/* shared.c: worker <-> UI handoff helpers. No InkView. */
#include "shared.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* macOS has no pthread_condattr_setclock: there the cv waits on
 * CLOCK_REALTIME. On Linux it uses CLOCK_MONOTONIC so wall clock jumps
 * (NTP, user setting the time) do not stretch or cut waits. */
#if defined(__linux__)
#define PBM_CV_CLOCK CLOCK_MONOTONIC
#define PBM_CV_SETCLOCK 1
#else
#define PBM_CV_CLOCK CLOCK_REALTIME
#define PBM_CV_SETCLOCK 0
#endif

void shared_init(shared_t *sh, int net_ok_initial)
{
    memset(sh, 0, sizeof *sh);
    pthread_mutex_init(&sh->mu, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
#if PBM_CV_SETCLOCK
    pthread_condattr_setclock(&ca, PBM_CV_CLOCK);
#endif
    pthread_cond_init(&sh->cv, &ca);
    pthread_condattr_destroy(&ca);
    sh->conn = CONN_STARTING;
    sh->net_ok = net_ok_initial ? 1 : 0;
}

void shared_destroy(shared_t *sh)
{
    state_free(sh->pending);
    sh->pending = NULL;
    img_free(sh->img_pending);
    sh->img_pending = NULL;
    pthread_cond_destroy(&sh->cv);
    pthread_mutex_destroy(&sh->mu);
}

int shared_show_page(shared_t *sh, const dash_state *st, int page)
{
    const char *id = "";
    const widget_t *mw = NULL;
    if (st && page >= 0 && page < st->n_pages) {
        id = st->pages[page].id;
        mw = state_find_image_on_page(st, page);
    }
    const char *src = mw ? mw->src : "";
    const char *owner = mw ? mw->img_owner : "";
    int w = mw ? mw->img_w : 0, h = mw ? mw->img_h : 0;
    pthread_mutex_lock(&sh->mu);
    int page_changed = strcmp(sh->shown_page, id) != 0;
    int img_changed = strcmp(sh->img_want, src) != 0 || strcmp(sh->img_want_owner, owner) != 0 ||
                      sh->img_want_w != w || sh->img_want_h != h;
    if (page_changed) {
        snprintf(sh->shown_page, sizeof sh->shown_page, "%s", id);
        sh->page_gen++;
    }
    if (img_changed) {
        snprintf(sh->img_want, sizeof sh->img_want, "%s", src);
        snprintf(sh->img_want_owner, sizeof sh->img_want_owner, "%s", owner);
        sh->img_want_w = w;
        sh->img_want_h = h;
    }
    if (page_changed || img_changed)
        pthread_cond_broadcast(&sh->cv);
    pthread_mutex_unlock(&sh->mu);
    return page_changed;
}

double mono_now(void)
{
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
        return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int shared_timedwait(shared_t *sh, double secs)
{
    if (secs < 0)
        secs = 0;
    struct timespec ts;
    clock_gettime(PBM_CV_CLOCK, &ts);
    time_t whole = (time_t)secs;
    long ns = ts.tv_nsec + (long)((secs - (double)whole) * 1e9);
    ts.tv_sec += whole + ns / 1000000000L;
    ts.tv_nsec = ns % 1000000000L;
    int rc = pthread_cond_timedwait(&sh->cv, &sh->mu, &ts);
    return rc == ETIMEDOUT ? 1 : 0;
}

const char *conn_state_name(conn_state c)
{
    switch (c) {
    case CONN_STARTING:   return "STARTING";
    case CONN_WAIT_NET:   return "WAIT_NET";
    case CONN_CONNECTING: return "CONNECTING";
    case CONN_LIVE:       return "LIVE";
    case CONN_RETRY:      return "RETRY";
    case CONN_STOPPED:    return "STOPPED";
    }
    return "?";
}
