/* main.c: pbmonitor app (InkView event loop, timers, input, lifecycle).
 * InkView is only touched here, in ui.c and platform.c, all on the main
 * thread. The network worker (net.c) hands results over through shared_t;
 * the 500 ms tick timer picks them up. */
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
#include "shared.h"
#include "state.h"
#include "ui.h"
#include "widgets.h"

#define CFG_PATH  PBM_DATA_DIR "/pbmonitor.cfg"
#define LOG_PATH  PBM_DATA_DIR "/pbmonitor.log"

#define TICK_MS          500
#define KEEP_MS          30000
#define NET_CHECK_TICKS  4      /* every 2 s */
#define HEARTBEAT_KEEPS  20     /* every 10 min */
#define WAKE_GAP_SEC     5.0    /* tick gap that means the device slept */
#define HEADER_TAP_Y     100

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

static int cur_page;              /* index into current->pages */
static char cur_page_id[65];      /* kept across updates: the page follows its id */
static int cur_batt = -1, cur_chg;

static unsigned long ticks, keeps;
static double start_mono, last_tick_mono;

static imenu menu_items[] = {
    { ITEM_HEADER, 0, (char *)"pbmonitor", NULL },
    { ITEM_ACTIVE, MI_REFRESH, (char *)"Refresh now", NULL },
    { ITEM_ACTIVE, MI_REDRAW, (char *)"Full redraw", NULL },
    { ITEM_ACTIVE, MI_WIFI, (char *)"Reconnect Wi-Fi", NULL },
    { ITEM_ACTIVE, MI_EXIT, (char *)"Exit", NULL },
    { 0, 0, NULL, NULL }
};

static void render(int force_full)
{
    if (in_background)
        return;   /* EVT_FOREGROUND redraws everything */
    ui_status s;
    s.conn = cur_conn;
    s.mode = cfg.mode;
    s.poll_interval = cfg.poll_interval_sec;
    s.last_ok_wall = cur_last_ok_wall;
    s.stale = cur_stale;
    s.err = cur_err[0] ? cur_err : (current ? NULL : connecting_msg);
    s.page = cur_page;
    s.battery = cur_batt;
    s.charging = cur_chg;
    ui_render(current, &s, force_full);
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

/* Remember the id of the shown page; called whenever cur_page is set. */
static void page_keep_id(void)
{
    if (current && cur_page >= 0 && cur_page < current->n_pages)
        snprintf(cur_page_id, sizeof cur_page_id, "%s", current->pages[cur_page].id);
}

static void page_turn(int dir)
{
    if (!current || current->n_pages <= 1) {
        LOGD("page turn %+d: %d page(s), ignored", dir, current ? current->n_pages : 0);
        return;
    }
    cur_page = page_step(cur_page, current->n_pages, dir);
    page_keep_id();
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
}

/* Bring Wi-Fi up (if it is down or `always`) and tell the worker.
 * need_net stays set when the connect was skipped by the 30 s gate, so the
 * next 2 s check tries again; while it waits in WAIT_NET the worker sets it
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

static void tick(void)
{
    ticks++;
    double now = mono_now();
    if (last_tick_mono > 0 && now - last_tick_mono > WAKE_GAP_SEC) {
        LOGI("tick gap %.1f s (device slept?), refreshing", now - last_tick_mono);
        request_refresh("wake");
    }
    last_tick_mono = now;

    if (ticks % NET_CHECK_TICKS == 0) {
        int up = plat_net_up(), need;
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
        if (sh.conn != cur_conn || strcmp(sh.err, cur_err) != 0)
            changed = 1;
        cur_conn = sh.conn;
        snprintf(cur_err, sizeof cur_err, "%s", sh.err);
    }
    /* Refreshed on every exchange without a seq bump: used for the stale
     * check and shown whenever something else causes a redraw. */
    cur_last_ok_wall = sh.last_ok_wall;
    cur_last_ok_mono = sh.last_ok_mono;
    pthread_mutex_unlock(&sh.mu);

    if (img) {
        LOGD("image %s %dx%d taken", img->src, img->w, img->h);
        widgets_set_image(img);   /* owns it now */
        changed = 1;
    }
    if (img_err_changed) {
        snprintf(cur_img_err, sizeof cur_img_err, "%s", img_err);
        widgets_set_image_error(cur_img_err);
        changed = 1;
    }

    if (taken) {
        state_free(current);
        current = taken;
        changed = 1;
        if (cur_page_id[0] && state_find_page(current, cur_page_id) < 0)
            LOGI("page '%s' gone, showing %d", cur_page_id,
                 page_follow(current, cur_page_id, cur_page));
        cur_page = page_follow(current, cur_page_id, cur_page);
        cur_page_id[0] = '\0';
        page_keep_id();
        LOGD("state v%lld taken, pages=%d widgets=%d", current->version, current->n_pages,
             current->n_widgets_all);
    }

    int stale = 0;
    if (cur_last_ok_mono > 0) {
        double limit = cfg.mode == MODE_POLL ? 2.0 * cfg.poll_interval_sec + 20
                                             : (double)cfg.sse_timeout_sec;
        stale = now - cur_last_ok_mono > limit;
    }
    if (stale != cur_stale) {
        LOGI("data %s", stale ? "stale" : "fresh again");
        cur_stale = stale;
        changed = 1;
    }

    if (changed)
        render(0);
    SetWeakTimer("pbm_tick", tick, TICK_MS);
}

static void keep(void)
{
    keeps++;
    plat_keepalive();
    if (battery_poll())
        render(0);   /* header only: a partial update */
    if (keeps % HEARTBEAT_KEEPS == 0) {
        pthread_mutex_lock(&sh.mu);
        conn_state c = sh.conn;
        pthread_mutex_unlock(&sh.mu);
        LOGI("heartbeat: uptime %.0f s, battery %d%%%s, net 0x%x, conn %s, ticks %lu",
             mono_now() - start_mono, cur_batt, cur_chg ? " charging" : "", QueryNetwork(),
             conn_state_name(c), ticks);
    }
    SetWeakTimer("pbm_keep", keep, KEEP_MS);
}

static void menu_done(int index)
{
    LOGI("menu: %d", index);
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
    LOGI("config: server_url=%s mode=%s poll_interval_sec=%d sse_timeout_sec=%d "
         "full_refresh_every=%d log_level=%d", cfg.server_url,
         cfg.mode == MODE_SSE ? "sse" : "poll", cfg.poll_interval_sec, cfg.sse_timeout_sec,
         cfg.full_refresh_every, cfg.log_level);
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
    shared_init(&sh, plat_net_up());
    if (net_start(&sh, &cfg, &worker) == 0) {
        net_running = 1;
    } else {
        LOGE("net_start failed");
        snprintf(cur_err, sizeof cur_err, "network worker did not start");
        render(0);
    }

    /* 6. timers */
    SetWeakTimer("pbm_tick", tick, TICK_MS);
    SetWeakTimer("pbm_keep", keep, KEEP_MS);
    inited = 1;
}

static void on_exit_(void)
{
    LOGI("exit");
    /* First, so a worker stuck in a DNS lookup cannot delay it. */
    plat_awake_end();
    ClearTimer(tick);
    ClearTimer(keep);
    if (net_running) {
        double t = mono_now();
        net_stop(&sh, worker);
        net_running = 0;
        LOGI("worker stopped in %.2f s", mono_now() - t);
    }
    shared_destroy(&sh);   /* frees an untaken pending state */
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

    switch (type) {
    case EVT_SHOW:
    case EVT_FOREGROUND:
        LOGI("%s", type == EVT_SHOW ? "EVT_SHOW" : "EVT_FOREGROUND");
        in_background = 0;
        plat_screen_check(type == EVT_SHOW ? "show" : "foreground");
        battery_poll();
        render(1);
        /* The first EVT_SHOW follows EVT_INIT; the worker has just started.
         * Later EVT_SHOWs (e.g. after the menu closes) reconnect only when
         * the data is not live, so using the menu does not drop the stream. */
        if (type == EVT_FOREGROUND)
            request_refresh("foreground");
        else if (shows++ > 0 && (cur_conn != CONN_LIVE || cur_stale))
            request_refresh("show");
        return 1;
    case EVT_BACKGROUND:
        LOGI("EVT_BACKGROUND");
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
        LOGD("tap %d,%d", par1, par2);
        if (par2 < HEADER_TAP_Y) {
            open_menu();
            return 1;
        }
        return 0;
    }
    return 0;
}

int main(void)
{
    InkViewMain(handler);
    return 0;
}
