/* main.c: pbmonitor app (InkView event loop, timers, input, lifecycle).
 * InkView is only touched here, in ui.c and platform.c, all on the main
 * thread. The network worker (net.c) hands results over through shared_t;
 * the tick timer picks them up: every 500 ms while something is happening
 * (a key, the menu, a page switch, a refresh, a map image on its way),
 * every 5 s when idle (uipolicy.h).
 * Deep idle (cfg deep_idle): on a page with a long period, once the worker
 * waits for the next poll and nothing else happens, Wi-Fi goes off and the
 * firmware may suspend (iv_sleepmode(1)) until a hard timer UI_DEEP_LEAD_SEC
 * before the page is due, or a key. Then Wi-Fi comes back, the worker is
 * nudged (it re-checks the due time on BOOTTIME) and fetches.
 * Replay (protocol.md *Replay* under `map`): a tap below the header on the
 * shown map with a replaySrc plays its strip (downloaded by the image
 * worker, or the one kept from the last time) on the "pbm_replay" timer;
 * render() is deferred until it ends with a FullUpdate. */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <curl/curl.h>
#include <inkview.h>

#include "config.h"
#include "log.h"
#include "net.h"
#include "platform.h"
#include "replay.h"
#include "shared.h"
#include "state.h"
#include "ui.h"
#include "uipolicy.h"
#include "widgets.h"

#define CFG_PATH  PBM_DATA_DIR "/pbmonitor.cfg"
#define LOG_PATH  PBM_DATA_DIR "/pbmonitor.log"

#define KEEP_MS             30000
#define FAST_SEC            10.0   /* fast ticks after a key, page switch, refresh */
#define START_FAST_SEC      30.0   /* ... and after the start */
#define NET_CHECK_FAST_SEC  2.0    /* QueryNetwork while ticking fast */
#define NET_CHECK_IDLE_SEC  30.0   /* ... and while idle (need_net is seen every tick) */
#define WAKE_GAP_SEC        (UI_TICK_IDLE_MS / 1000.0 + 5.0)   /* tick gap: the device slept */
#define STALE_GRACE_SEC     10.0   /* after a page switch STALE may not come on */
#define HEADER_TAP_Y        UI_HEADER_H

enum { MI_REFRESH = 101, MI_REDRAW, MI_WIFI, MI_EXIT };

static pbm_config cfg;
static shared_t sh;
static pthread_t worker;
static int inited, net_running, in_background, shows;

static dash_state *current;
static unsigned seen_seq;
static char cur_img_err[128];   /* last image error handed to widgets */
static conn_state cur_conn = CONN_STARTING;
static char cur_err[128];
static time_t cur_last_ok_wall;
static double cur_last_ok_mono;
static int cur_stale;
static char connecting_msg[300];

static time_t page_wall[PBM_MAX_PAGES];   /* "Updated" per page of current (ui_page_times) */
static int cur_page;              /* index into current->pages */
static char cur_page_id[65];      /* kept across updates: the page follows its id */
static int cur_batt = -1, cur_chg;

static unsigned long ticks, keeps;
static double start_mono, last_tick_mono;
static double fast_until;         /* tick fast until then (mono) */
static int tick_armed_ms;         /* period the tick timer was last armed with, 0 = none */
static double last_net_check;     /* mono of the last QueryNetwork check */
static double page_switch_mono;   /* mono of the last page switch */
static char cur_img_src[256];     /* src of the last image taken */
static int menu_open;
static double last_render_mono;   /* mono of the last render() that drew */
static double last_heartbeat;     /* mono of the last heartbeat line (ui_heartbeat_due) */

/* replay */
static rp_sched rp;               /* RP_IDLE: no replay */
static pbm_replay *rep_strip;     /* the last strip downloaded (kept for the next tap) */
static int rep_frame_ms, rep_hold_ms;   /* of the map the replay started on */
static double rep_t0;             /* mono of the tap */
static double rep_play_t0;        /* mono of the first frame */
static int rep_frames;            /* frames drawn in this replay */

/* deep idle */
static int deep_on;               /* cfg.deep_idle, until turned off for the session */
static int deep_active;           /* the hard timer is set and iv_sleepmode is 1 */
static int deep_fails;            /* failed wake reconnects in a row */
static unsigned long deep_count;
static double deep_slept;         /* total seconds in deep idle (BOOTTIME) */
static double deep_t_boot, deep_t_mono;
static char deep_why[32];         /* last reason for not entering (logged on change) */
static int deep_wifi_off;         /* Wi-Fi was turned off by deep idle, not powered on since */
static int deep_hide_wait;        /* do not show WAIT_NET: planned reconnect (ui_conn_shown) */

static imenu menu_items[] = {
    { ITEM_HEADER, 0, (char *)"pbmonitor", NULL },
    { ITEM_ACTIVE, MI_REFRESH, (char *)"Refresh now", NULL },
    { ITEM_ACTIVE, MI_REDRAW, (char *)"Full redraw", NULL },
    { ITEM_ACTIVE, MI_WIFI, (char *)"Reconnect Wi-Fi", NULL },
    { ITEM_ACTIVE, MI_EXIT, (char *)"Exit", NULL },
    { 0, 0, NULL, NULL }
};

/* Poll period of the shown page (protocol.md *Polling*). */
static int shown_period(void)
{
    int rs = 0;
    if (current && cur_page >= 0 && cur_page < current->n_pages)
        rs = current->pages[cur_page].refresh_sec;
    return config_page_period(&cfg, rs);
}

static void render(int force_full)
{
    if (in_background)
        return;   /* EVT_FOREGROUND redraws everything */
    if (rp.phase != RP_IDLE)
        return;   /* the replay ends with a render (replay_run, or replay_stop's caller) */
    last_render_mono = mono_now();
    ui_status s;
    s.conn = cur_conn;
    s.poll_interval = shown_period();
    s.last_ok_wall = cur_last_ok_wall;
    s.changed_wall = (current && cur_page >= 0 && cur_page < current->n_pages)
                         ? page_wall[cur_page] : 0;
    s.stale = cur_stale;
    s.err = cur_err[0] ? cur_err : (current ? NULL : connecting_msg);
    s.page = cur_page;
    s.battery = cur_batt;
    s.charging = cur_chg;
    ui_render(current, &s, force_full);
}

static void tick(void);
static void keep(void);

/* CLOCK_MONOTONIC (stops while suspended), next to mono_now (BOOTTIME). */
static double mono_raw(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* (Re)arm the tick timer with the period the policy wants now. */
static void tick_arm(void)
{
    int ms = ui_tick_ms(mono_now(), fast_until);
    if (ms != tick_armed_ms)
        LOGD("tick: %d ms", ms);
    tick_armed_ms = ms;
    SetWeakTimer("pbm_tick", tick, ms);
}

/* Something is happening: tick fast for `secs`. Re-arms at once when the
 * timer is on the slow period, so the next result shows within 500 ms. */
static void go_fast(double secs)
{
    double until = mono_now() + secs;
    if (until > fast_until)
        fast_until = until;
    if (inited && tick_armed_ms != UI_TICK_FAST_MS)
        tick_arm();
}

/* Read the battery; 1 when the percent or the charging flag changed. */
static int battery_poll(void)
{
    int pct, chg;
    plat_battery(&pct, &chg);
    int changed = pct != cur_batt || chg != cur_chg;
    if (chg != cur_chg)
        LOGI("battery: %s, %d%%", chg ? "charging" : "not charging", pct);
    else if (pct != cur_batt)
        LOGD("battery: %d%%", pct);
    cur_batt = pct;
    cur_chg = chg;
    return changed;
}

/* Remember the id of the shown page and tell the worker (it polls only that
 * page, and the image worker downloads only its map); called whenever
 * cur_page is set. */
static void page_keep_id(void)
{
    if (current && cur_page >= 0 && cur_page < current->n_pages)
        snprintf(cur_page_id, sizeof cur_page_id, "%s", current->pages[cur_page].id);
    if (net_running)
        shared_show_page(&sh, current, cur_page);
}

/* ---- replay ------------------------------------------------------------ */

static void replay_timer(void);

/* Stop a replay in any phase (a tap, a page key, the menu, show/background):
 * cancel a download, free the frame buffers. The caller redraws (the screen
 * still shows a frame or a message). Returns 1 if one was running. */
static int replay_stop(const char *why)
{
    if (rp.phase == RP_IDLE)
        return 0;
    LOGI("replay: stopped (%s) after %d frame(s), %.1f s since the tap", why, rep_frames,
         mono_now() - rep_t0);
    if (rp.phase == RP_LOADING && net_running)
        shared_replay_cancel(&sh);
    rp_stop(&rp);
    ClearTimer(replay_timer);
    widgets_replay_end();
    widgets_touch_image();
    ui_replay_reset();
    return 1;
}

/* Run the scheduler now and arm the timer for its next step. */
static void replay_run(void)
{
    double now = mono_now();
    if (rp.phase == RP_LOADING) {
        pbm_replay *got = NULL;
        char err[128];
        int r = shared_replay_take(&sh, &got, err, sizeof err, NULL);
        if (r > 0) {
            replay_free(rep_strip);
            rep_strip = got;
            LOGI("replay: strip %s taken, %d frames %dx%d, %.1f s after the tap", got->src,
                 got->n, got->w, got->h, now - rep_t0);
            rp_loaded(&rp, got->n, rep_frame_ms / 1000.0, rep_hold_ms / 1000.0, now);
        } else if (r < 0) {
            char msg[160];
            snprintf(msg, sizeof msg, "Replay failed: %s", err[0] ? err : "error");
            LOGW("replay: download failed after %.1f s: %s", now - rep_t0, err);
            rp_error(&rp, now);
            ui_replay_message(msg);
        }
    }
    rp_phase was = rp.phase;
    int frame = 0;
    double next_in = -1;
    rp_action a = rp_step(&rp, now, &frame, &next_in);
    switch (a) {
    case RPA_DRAW:
        if (frame == 0)
            rep_play_t0 = now;
        ui_replay_frame(rep_strip, frame);
        rep_frames++;
        break;
    case RPA_TIMEOUT:
        LOGW("replay: download timed out after %.0f s", now - rep_t0);
        if (net_running)
            shared_replay_cancel(&sh);
        ui_replay_message("Replay failed: timeout");
        break;
    case RPA_FINISH:
        widgets_replay_end();
        widgets_touch_image();   /* the map rect is redrawn */
        ui_replay_reset();
        if (was == RP_ERROR) {
            LOGI("replay: error shown, back to the still image");
            render(0);           /* a partial over the map (and whatever else changed) */
        } else {
            LOGI("replay: done, %d frame(s) in %.1f s (%.1f s since the tap), full refresh",
                 rep_frames, now - rep_play_t0, now - rep_t0);
            render(1);
        }
        break;
    case RPA_NONE:
        break;
    }
    if (rp.phase == RP_IDLE)
        return;
    /* the draw took time: next_in counts from `now` */
    next_in -= mono_now() - now;
    if (rp.phase == RP_LOADING && next_in > 0.25)
        next_in = 0.25;          /* look for the strip 4 times a second */
    int ms = next_in > 0.01 ? (int)(next_in * 1000.0 + 0.5) : 10;
    SetWeakTimer("pbm_replay", replay_timer, ms);
}

static void replay_timer(void)
{
    replay_run();
}

/* A tap below the header: start a replay of the shown map, if it has a
 * replaySrc. Returns 1 when one started. */
static int replay_start(void)
{
    const widget_t *drawn = NULL;
    rect r;
    if (!current || cur_page < 0 || cur_page >= current->n_pages || !ui_image_rect(&drawn, &r)) {
        LOGI("tap: no map with a replay on the screen");
        return 0;
    }
    /* The drawn copy is stale when only replaySrc changed (no redraw) or a
     * new src still downloads: take the replay fields from the current state
     * (the same widget id on the shown page), the size from the drawn map. */
    const page_t *pg = &current->pages[cur_page];
    const widget_t *cw = NULL;
    for (int i = 0; i < pg->n_widgets && !cw; i++)
        if (strcmp(pg->widgets[i].id, drawn->id) == 0)
            cw = &pg->widgets[i];
    if (!cw || cw->kind != W_MAP || !cw->replay_src[0]) {
        LOGI("tap: no map with a replay on the screen");
        return 0;
    }
    static widget_t tw;   /* the drawn map with the current replay fields */
    memcpy(&tw, drawn, sizeof tw);
    memcpy(tw.replay_src, cw->replay_src, sizeof tw.replay_src);
    tw.replay_frame_ms = cw->replay_frame_ms;
    tw.replay_hold_ms = cw->replay_hold_ms;
    const widget_t *w = &tw;
    rep_t0 = mono_now();
    rep_frames = 0;
    rep_play_t0 = 0;
    rep_frame_ms = w->replay_frame_ms;
    rep_hold_ms = w->replay_hold_ms;
    if (rep_strip && strcmp(rep_strip->src, w->replay_src) == 0 && rep_strip->w == w->img_w &&
        rep_strip->h == w->img_h) {
        LOGI("replay: start %s (kept strip, %d frames, %d ms each, hold %d ms)", w->replay_src,
             rep_strip->n, rep_frame_ms, rep_hold_ms);
        rp_loaded(&rp, rep_strip->n, rep_frame_ms / 1000.0, rep_hold_ms / 1000.0, rep_t0);
    } else {
        if (!net_running || shared_replay_request(&sh, w) != 0) {
            LOGW("replay: cannot request %s", w->replay_src);
            return 0;
        }
        replay_free(rep_strip);   /* out of date: the server has only the current strip */
        rep_strip = NULL;
        LOGI("replay: start %s (download, %d ms each, hold %d ms)", w->replay_src,
             rep_frame_ms, rep_hold_ms);
        rp_load(&rp, rep_t0);
        ui_replay_message("Loading replay");
    }
    go_fast(FAST_SEC);
    SetWeakTimer("pbm_replay", replay_timer, 10);
    return 1;
}

static void page_turn(int dir)
{
    int stopped = replay_stop("page key");
    if (!current || current->n_pages <= 1) {
        LOGD("page turn %+d: %d page(s), ignored", dir, current ? current->n_pages : 0);
        if (stopped)
            render(1);   /* back to the still image */
        return;
    }
    cur_page = page_step(cur_page, current->n_pages, dir);
    page_switch_mono = mono_now();
    page_keep_id();   /* the worker fetches at once if the page is due */
    go_fast(FAST_SEC);
    LOGI("page %d/%d '%s'", cur_page + 1, current->n_pages, cur_page_id);
    render(0);   /* ui sees the page id change and does a FullUpdate */
}

static void request_refresh(const char *why)
{
    LOGI("refresh requested (%s)", why);
    pthread_mutex_lock(&sh.mu);
    sh.force = 1;
    pthread_cond_broadcast(&sh.cv);
    pthread_mutex_unlock(&sh.mu);
    go_fast(FAST_SEC);
}

/* Wake the worker without forcing a fetch: it looks at the clock again and
 * fetches only if the shown page is due (after a sleep its cv wait does not
 * count the suspended time). */
static void nudge_worker(const char *why)
{
    LOGI("worker nudged (%s): fetch if the page is due", why);
    pthread_mutex_lock(&sh.mu);
    pthread_cond_broadcast(&sh.cv);
    pthread_mutex_unlock(&sh.mu);
    last_net_check = 0;   /* check Wi-Fi on the next tick */
    go_fast(FAST_SEC);
}

/* Bring Wi-Fi up (if it is down or `always`) and tell the worker.
 * need_net stays set when the connect was skipped by the 30 s gate, so the
 * next tick tries again; while it waits in WAIT_NET the worker sets it
 * again on every step anyway, so a long outage keeps getting retries. */
static void net_kick(int always)
{
    int up = plat_net_up();
    if (always || !up) {
        if (plat_net_connect() == PLAT_NET_SKIPPED && !(up = plat_net_up())) {
            pthread_mutex_lock(&sh.mu);
            sh.net_ok = 0;
            pthread_mutex_unlock(&sh.mu);
            return;
        }
        up = plat_net_up();
        /* NetConnect blocks the main thread; do not mistake that for sleep. */
        last_tick_mono = mono_now();
    }
    pthread_mutex_lock(&sh.mu);
    sh.net_ok = up;
    sh.net_gen++;
    sh.need_net = 0;
    pthread_cond_broadcast(&sh.cv);
    pthread_mutex_unlock(&sh.mu);
    LOGI("net: %s, net_gen bumped", up ? "up" : "down");
}

/* Log the heartbeat line when UI_HEARTBEAT_SEC (BOOTTIME) have passed since
 * the last one. Called from keep() and on deep-idle entry and wake, since
 * keep() does not run during a steady deep idle. */
static void heartbeat(void)
{
    if (!ui_heartbeat_due(mono_now(), &last_heartbeat))
        return;
    pthread_mutex_lock(&sh.mu);
    conn_state c = sh.conn;
    pthread_mutex_unlock(&sh.mu);
    LOGI("heartbeat: uptime %.0f s, battery %d%%%s, current %ld uA, net 0x%x, conn %s, "
         "ticks %lu (now every %d ms), deep idle %s: %lu times, %.0f s slept",
         mono_now() - start_mono, cur_batt, cur_chg ? " charging" : "",
         plat_battery_current_ua(), QueryNetwork(), conn_state_name(c), ticks, tick_armed_ms,
         deep_on ? "on" : "off", deep_count, deep_slept);
}

/* ---- deep idle ---------------------------------------------------------- */

static void deep_timer(void);

/* After a wake: Wi-Fi back on (without the 30 s gate), tell the worker.
 * Runs from a short timer so a key that woke the device is drawn first. */
static void deep_reconnect(void)
{
    if (deep_active)
        return;   /* back in deep idle already (cannot happen within 100 ms) */
    double t0 = mono_now();
    int rc = plat_net_connect_now();   /* WiFiPower(1) first, even if the connect fails */
    deep_wifi_off = 0;
    int up = plat_net_up();
    double ms = (mono_now() - t0) * 1000.0;
    last_tick_mono = mono_now();   /* the connect blocked the main thread */
    last_net_check = last_tick_mono;
    pthread_mutex_lock(&sh.mu);
    sh.net_ok = up;
    if (up)
        sh.net_gen++;
    sh.need_net = 0;
    pthread_cond_broadcast(&sh.cv);
    pthread_mutex_unlock(&sh.mu);
    if (up) {
        LOGI("deep idle: reconnect ok in %.0f ms", ms);
    } else {
        LOGW("deep idle: reconnect failed in %.0f ms (rc=%d)", ms, rc);
        deep_hide_wait = 0;   /* not planned any more: let WAIT_NET show */
    }
    if (ui_deep_reconnect_done(&deep_fails, up) && deep_on) {
        deep_on = 0;
        LOGW("deep idle: reconnect failed %d times in a row, deep idle off for this session",
             deep_fails);
    }
    nudge_worker("deep idle wake");
}

/* End deep idle (timer, key, or another wake event). */
static void deep_wake(const char *reason)
{
    if (!deep_active)
        return;
    deep_active = 0;
    plat_deep_wake(deep_timer);
    double b = mono_now() - deep_t_boot, m = mono_raw() - deep_t_mono;
    deep_slept += b;
    LOGI("deep idle wake (%s): slept %.1f s by BOOTTIME, %.1f s by MONOTONIC (suspended ~%.1f s)",
         reason, b, m, b - m);
    last_tick_mono = mono_now();   /* not a tick gap: we know why */
    deep_hide_wait = 1;            /* the worker may wait for Wi-Fi until the reconnect */
    if (battery_poll())
        render(0);                 /* ui_render redraws the header only past UI_BATT_STEP */
    heartbeat();
    go_fast(FAST_SEC);             /* re-arms the tick timer */
    SetWeakTimer("pbm_keep", keep, KEEP_MS);
    SetWeakTimer("pbm_deep_net", deep_reconnect, 100);
}

static void deep_timer(void)
{
    deep_wake("timer");
}

/* At the end of a tick: enter deep idle if the policy says so. Returns 1
 * when it did (the tick timer is then not re-armed). */
static int deep_try(double now, int img_coming)
{
    if (!deep_on || !net_running || deep_active)
        return 0;
    ui_deep_in d;
    memset(&d, 0, sizeof d);
    d.enabled = deep_on;
    d.period = shown_period();
    d.min_period = cfg.deep_idle_min_sec;
    d.since_render = now - last_render_mono;
    d.now = now;
    const char *why = "";
    /* Decide under the lock and take net_ok away in the same section, so
     * neither worker starts a download between the check and Wi-Fi off;
     * the worker asks for Wi-Fi (need_net) if it polls before the wake. */
    pthread_mutex_lock(&sh.mu);
    d.worker_waiting = sh.wait_due > 0;
    d.due = sh.wait_due;
    d.img_busy = sh.img_busy || sh.rep_busy || img_coming;
    int untaken = sh.seq != seen_seq;
    d.ui_busy = menu_open || in_background || now < fast_until || untaken || !current ||
                rp.phase != RP_IDLE;
    int ms = ui_deep_idle_ms(&d, &why);
    if (ms > 0)
        sh.net_ok = 0;
    pthread_mutex_unlock(&sh.mu);
    if (ms <= 0) {
        if (strcmp(why, deep_why) != 0) {
            LOGD("deep idle: not now (%s)", why);
            snprintf(deep_why, sizeof deep_why, "%s", why);
        }
        return 0;
    }
    deep_why[0] = '\0';
    ClearTimer(tick);
    ClearTimer(keep);
    tick_armed_ms = 0;
    heartbeat();   /* before Wi-Fi off: keep() does not run in deep idle */
    plat_net_off();
    deep_wifi_off = 1;
    deep_count++;
    deep_active = 1;
    deep_t_boot = mono_now();
    deep_t_mono = mono_raw();
    LOGI("deep idle #%lu: page '%s' period %d s, due in %.0f s, wake in %.1f s, current %ld uA",
         deep_count, cur_page_id[0] ? cur_page_id
                     : (current && cur_page < current->n_pages ? current->pages[cur_page].id : "?"),
         d.period, d.due - now, ms / 1000.0, plat_battery_current_ua());
    plat_deep_sleep(ms, deep_timer);
    return 1;
}

static void tick(void)
{
    ticks++;
    double now = mono_now();
    if (last_tick_mono > 0 && now - last_tick_mono > WAKE_GAP_SEC) {
        LOGI("tick gap %.1f s (device slept?)", now - last_tick_mono);
        nudge_worker("wake");
    }
    last_tick_mono = now;

    /* Wi-Fi: QueryNetwork every 2 s while fast, every 30 s while idle;
     * need_net (the worker waits for Wi-Fi) is acted on at every tick. */
    pthread_mutex_lock(&sh.mu);
    int need = sh.need_net;
    pthread_mutex_unlock(&sh.mu);
    double check_every = tick_armed_ms == UI_TICK_FAST_MS ? NET_CHECK_FAST_SEC : NET_CHECK_IDLE_SEC;
    if (need || now - last_net_check >= check_every) {
        last_net_check = now;
        int up = plat_net_up();
        pthread_mutex_lock(&sh.mu);
        if (sh.net_ok != up) {
            LOGI("net: %s", up ? "up" : "down");
            if (up)
                sh.net_gen++;   /* came back on its own: reload the resolver */
            pthread_cond_broadcast(&sh.cv);
        }
        sh.net_ok = up;
        need = sh.need_net;
        pthread_mutex_unlock(&sh.mu);
        if (need)
            net_kick(0);
    }

    int changed = 0;
    dash_state *taken = NULL;
    pbm_image *img = NULL;
    char img_err[sizeof cur_img_err];
    int img_err_changed = 0;
    pthread_mutex_lock(&sh.mu);
    if (sh.seq != seen_seq) {
        seen_seq = sh.seq;
        taken = sh.pending;
        sh.pending = NULL;
        img = sh.img_pending;
        sh.img_pending = NULL;
        if (strcmp(sh.img_err, cur_img_err) != 0) {
            snprintf(img_err, sizeof img_err, "%s", sh.img_err);
            img_err_changed = 1;
        }
        if (strcmp(sh.err, cur_err) != 0)
            changed = 1;
        snprintf(cur_err, sizeof cur_err, "%s", sh.err);
    }
    /* Every conn change bumps seq, so reading it on every tick is the same,
     * and it also shows a WAIT_NET hidden until a failed wake reconnect. */
    conn_state shown_conn = ui_conn_shown(sh.conn, cur_conn, &deep_hide_wait);
    if (shown_conn != cur_conn) {
        cur_conn = shown_conn;
        changed = 1;
    }
    /* Refreshed on every exchange without a seq bump: used for the stale
     * check and for the conn label. */
    cur_last_ok_wall = sh.last_ok_wall;
    cur_last_ok_mono = sh.last_ok_mono;
    /* a map image on its way to the shown page: tick fast for it (not
     * while the workers wait for Wi-Fi or back off after an error) */
    int img_coming = sh.img_want[0] && strcmp(sh.img_want, img ? img->src : cur_img_src) != 0 &&
                     !sh.img_err[0] && sh.net_ok && sh.conn == CONN_LIVE;
    pthread_mutex_unlock(&sh.mu);

    if (img) {
        LOGD("image %s %dx%d taken", img->src, img->w, img->h);
        snprintf(cur_img_src, sizeof cur_img_src, "%s", img->src);
        widgets_set_image(img);   /* owns it now */
        changed = 1;
    }
    if (img_err_changed) {
        snprintf(cur_img_err, sizeof cur_img_err, "%s", img_err);
        widgets_set_image_error(cur_img_err);
        changed = 1;
    }

    if (taken) {
        /* "Updated" moves only for pages whose content changed */
        time_t nt[PBM_MAX_PAGES];
        ui_page_times(current, page_wall, taken, nt,
                      cur_last_ok_wall ? cur_last_ok_wall : time(NULL));
        memcpy(page_wall, nt, sizeof page_wall);
        state_free(current);
        current = taken;
        changed = 1;
        if (cur_page_id[0] && state_find_page(current, cur_page_id) < 0) {
            LOGI("page '%s' gone, showing %d", cur_page_id,
                 page_follow(current, cur_page_id, cur_page));
            replay_stop("page gone");   /* the render below is a full one (page change) */
        }
        cur_page = page_follow(current, cur_page_id, cur_page);
        cur_page_id[0] = '\0';
        page_keep_id();
        LOGD("state v%lld taken, pages=%d widgets=%d", current->version, current->n_pages,
             current->n_widgets_all);
    }

    int stale = 0;
    if (cur_last_ok_mono > 0)
        stale = now - cur_last_ok_mono > 2.0 * shown_period() + 20;
    /* Just after a page switch the worker may not have copied the new
     * page's times yet (it may be in a fetch); its fetch follows anyway. */
    if (stale && !cur_stale && page_switch_mono > 0 && now - page_switch_mono < STALE_GRACE_SEC)
        stale = 0;
    if (stale != cur_stale) {
        LOGI("data %s", stale ? "stale" : "fresh again");
        cur_stale = stale;
        changed = 1;
    }

    if (changed)
        render(0);
    if (img_coming)
        go_fast(1.0);
    if (deep_try(now, img_coming))
        return;
    tick_arm();
}

static void keep(void)
{
    keeps++;
    /* deep_try clears this timer, so it should not fire in deep idle; if it
     * does, do not undo iv_sleepmode(1), and NetMgrPing is pointless while
     * Wi-Fi is off. */
    if (!deep_active && !deep_wifi_off)
        plat_keepalive();
    if (battery_poll())
        render(0);   /* header only: a partial update */
    heartbeat();
    SetWeakTimer("pbm_keep", keep, KEEP_MS);
}

static void menu_done(int index)
{
    LOGI("menu: %d", index);
    menu_open = 0;
    go_fast(FAST_SEC);
    switch (index) {
    case MI_REFRESH: request_refresh("menu"); break;
    case MI_REDRAW:  render(1); break;
    case MI_WIFI:    net_kick(1); break;
    case MI_EXIT:    CloseApp(); break;
    default:         break;   /* cancelled */
    }
}

static void open_menu(void)
{
    if (replay_stop("menu"))
        render(1);
    menu_open = 1;
    OpenMenu(menu_items, MI_REFRESH, ScreenWidth() / 4, HEADER_TAP_Y, menu_done);
}

static void on_init(void)
{
    /* 1. data dir, config, log */
    if (mkdir(PBM_DATA_DIR, 0755) != 0 && errno != EEXIST)
        LOGE("mkdir %s: %s", PBM_DATA_DIR, strerror(errno));
    config_defaults(&cfg);
    char err[256] = "";
    int cr = config_load(&cfg, CFG_PATH, err, sizeof err);
    if (cr == 1 && config_write_sample(CFG_PATH) != 0)
        LOGE("could not write sample config %s", CFG_PATH);
    log_open(LOG_PATH, cfg.log_level);
    const char *fw = GetSoftwareVersion(), *model = GetDeviceModel();
    LOGI("---- pbmonitor start: fw=%s model=%s screen=%dx%d", fw ? fw : "?",
         model ? model : "?", ScreenWidth(), ScreenHeight());
    if (cr == 1)
        LOGW("config %s missing: defaults used, sample written", CFG_PATH);
    else if (cr < 0)
        LOGW("config %s: %s", CFG_PATH, err);
    LOGI("config: server_url=%s poll_interval_sec=%d refresh_min_sec=%d "
         "full_refresh_every=%d log_level=%d deep_idle=%d deep_idle_min_sec=%d", cfg.server_url,
         cfg.poll_interval_sec, cfg.refresh_min_sec, cfg.full_refresh_every, cfg.log_level,
         cfg.deep_idle, cfg.deep_idle_min_sec);
    deep_on = cfg.deep_idle;
    plat_screen_init();   /* before the first drawing */

    /* 2. stay awake */
    plat_awake_begin();

    /* 3. curl */
    CURLcode cc = curl_global_init(CURL_GLOBAL_ALL);
    if (cc != CURLE_OK)
        LOGE("curl_global_init: %s", curl_easy_strerror(cc));
    LOGI("%s", curl_version());

    /* 4. first frame */
    snprintf(connecting_msg, sizeof connecting_msg, "Connecting to %s", cfg.server_url);
    ui_init(&cfg);
    battery_poll();
    render(1);

    /* 5. worker */
    start_mono = mono_now();
    last_heartbeat = start_mono;
    shared_init(&sh, plat_net_up());
    if (net_start(&sh, &cfg, &worker) == 0) {
        net_running = 1;
    } else {
        LOGE("net_start failed");
        snprintf(cur_err, sizeof cur_err, "network worker did not start");
        render(0);
    }

    /* 6. timers */
    fast_until = mono_now() + START_FAST_SEC;
    tick_arm();
    SetWeakTimer("pbm_keep", keep, KEEP_MS);
    inited = 1;
}

static void on_exit_(void)
{
    LOGI("exit");
    /* First, so a worker stuck in a DNS lookup cannot delay it. */
    if (deep_active) {
        deep_active = 0;
        plat_deep_wake(deep_timer);
    }
    if (deep_wifi_off) {
        /* leave the reader as it was: Wi-Fi powered (no connect needed) */
        deep_wifi_off = 0;
        LOGI("exit: Wi-Fi was off for deep idle, WiFiPower(1)=%d", WiFiPower(1));
    }
    plat_awake_end();
    ClearTimer(tick);
    ClearTimer(keep);
    ClearTimer(deep_reconnect);
    ClearTimer(replay_timer);
    rp_stop(&rp);
    if (net_running) {
        double t = mono_now();
        net_stop(&sh, worker);
        net_running = 0;
        LOGI("worker stopped in %.2f s", mono_now() - t);
    }
    shared_destroy(&sh);   /* frees an untaken pending state and strip */
    replay_free(rep_strip);
    rep_strip = NULL;
    state_free(current);
    current = NULL;
    ui_close();
    curl_global_cleanup();
    LOGI("---- pbmonitor end");
    log_close();
    inited = 0;
}

static int on_key(int code)
{
    LOGI("key %d (0x%x)", code, code);
    go_fast(FAST_SEC);
    switch (code) {
    case IV_KEY_MENU: open_menu(); return 1;
    case IV_KEY_LEFT:
    case IV_KEY_PREV:
    case IV_KEY_PREV2: page_turn(-1); return 1;
    case IV_KEY_RIGHT:
    case IV_KEY_NEXT:
    case IV_KEY_NEXT2: page_turn(+1); return 1;
    case IV_KEY_BACK:
    case IV_KEY_HOME: CloseApp(); return 1;
    default:          return 0;
    }
}

static int handler(int type, int par1, int par2)
{
    switch (type) {
    case EVT_INIT:
        on_init();
        return 1;
    case EVT_EXIT:
        if (inited)
            on_exit_();
        return 1;
    }
    if (!inited)
        return 0;

    if (deep_active) {
        switch (type) {
        case EVT_KEYPRESS:
        case EVT_KEYRELEASE:
        case EVT_KEYREPEAT:
        case EVT_KEYPRESS_EXT:
        case EVT_KEYRELEASE_EXT:
        case EVT_KEYREPEAT_EXT: deep_wake("key"); break;
        case EVT_POINTERDOWN:
        case EVT_POINTERUP:     deep_wake("tap"); break;
        case EVT_SHOW:          deep_wake("show"); break;
        case EVT_FOREGROUND:    deep_wake("foreground"); break;
        case EVT_BACKGROUND:    deep_wake("background"); break;
        default:                LOGD("event %d during deep idle", type); break;
        }
    }

    switch (type) {
    case EVT_SHOW:
    case EVT_FOREGROUND:
        LOGI("%s", type == EVT_SHOW ? "EVT_SHOW" : "EVT_FOREGROUND");
        in_background = 0;
        replay_stop(type == EVT_SHOW ? "show" : "foreground");
        plat_screen_check(type == EVT_SHOW ? "show" : "foreground");
        battery_poll();
        render(1);
        /* The first EVT_SHOW follows EVT_INIT; the worker has just started.
         * Later EVT_SHOWs (e.g. after the menu closes) reconnect only when
         * the data is not live, so using the menu does not cause a fetch.
         * EVT_FOREGROUND fetches only when the shown page is due. */
        if (type == EVT_FOREGROUND)
            nudge_worker("foreground");
        else if (shows++ > 0 && (cur_conn != CONN_LIVE || cur_stale))
            request_refresh("show");
        return 1;
    case EVT_BACKGROUND:
        LOGI("EVT_BACKGROUND");
        replay_stop("background");
        in_background = 1;
        return 1;
    case EVT_KEYPRESS:
        return on_key(par1);
    case EVT_KEYRELEASE:
    case EVT_KEYREPEAT:
    case EVT_KEYPRESS_EXT:
    case EVT_KEYRELEASE_EXT:
    case EVT_KEYREPEAT_EXT:
        LOGI("key ev=%d code=%d (0x%x)", type, par1, par1);   /* logged only; EVT_KEYPRESS acts */
        return 0;
    case EVT_POINTERUP:
        LOGI("tap %d,%d", par1, par2);
        if (par2 < HEADER_TAP_Y) {
            open_menu();
            return 1;
        }
        if (replay_stop("tap")) {
            render(1);   /* back to the still image */
            return 1;
        }
        return replay_start();
    }
    return 0;
}

int main(void)
{
    InkViewMain(handler);
    return 0;
}
