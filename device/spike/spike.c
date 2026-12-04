/* pbspike: probe app for PB627 device behaviour behind pbmonitor.
 *
 * At start it logs the firmware, model, sleep mode and which power/network
 * APIs libinkview exports. Then it keeps the device awake, brings up Wi-Fi,
 * does one GET <server_url>/api/health and logs a heartbeat every 30 s.
 *
 * Menu key = experiment menu (tap an item):
 *   E1  Wi-Fi off/on cycles (NetDisconnect + WiFiPower(0), wait, WiFiPower(1)
 *       + NetConnectSilent + GET /api/health); timings, failures, summary.
 *   E2  CPU suspend with the dashboard on screen, 3 cycles of 60 s per variant:
 *       a  iv_sleepmode(1) + SetHardTimer
 *       b  iv_sleepmode(1) + SetHardTimer + ForcingSleep()
 *       c  SetHardTimer + GoSleep(ms, 0)
 *       d  SetHardTimer + GoSleep(ms, 1)
 *       Logs wall/MONOTONIC/BOOTTIME gaps, whether the timer fired, a cond var
 *       worker thread's view, and Wi-Fi state after the wake.
 *   E3  dump of /sys/class/power_supply/<dev>/<file>, then current/voltage samples with
 *       Wi-Fi on, off, on.
 *   E4  Wi-Fi idle for 60 min with no NetMgrPing (sleep mode stays 0).
 * Left/Right with no experiment running = the old bitmap test screens.
 * Exit only from the menu (the power key must not end an E2 run).
 *
 * Every log line: wall time, [m=MONOTONIC b=BOOTTIME] seconds, text.
 * Result lines start with "E1 RESULT", "E2 RESULT", "E3 RESULT", "E4 RESULT".
 * Log: /mnt/ext1/pbmonitor/spike.log
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <inkview.h>
#ifndef SPIKE_NO_CURL
#include <curl/curl.h>
#endif

#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME 7
#endif

#define DATA_DIR  "/mnt/ext1/pbmonitor"
#define LOG_PATH  DATA_DIR "/spike.log"
#define CFG_PATH  DATA_DIR "/pbmonitor.cfg"
#define PS_DIR    "/sys/class/power_supply"
#define TICK_MS   30000

static FILE *logf_;
static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
static ifont *font;
static int saved_sleepmode = -1;
static int ticks;
static char server_url[256] = "http://192.168.1.10:8080";
static char screen[1024];    /* fixed info lines */
static char status[1536];    /* experiment status lines */
static int mode;             /* 0 = info/status text, 1..BM_MODES-1 = bitmap tests */

/* optional APIs, looked up at run time so a missing one is a log line, not a
 * load failure */
static int (*p_netmgr_ping)(void);
static int (*p_net_connect_silent)(const char *);
static int (*p_net_disconnect)(void);
static int (*p_get_net_state)(void);
static int (*p_last_net_error)(void);
static int (*p_go_sleep)(int, int);
static void (*p_forcing_sleep)(void);

/* ---- time and log -------------------------------------------------------- */

static double clk(clockid_t id)
{
    struct timespec ts;
    if (clock_gettime(id, &ts) != 0) return -1;
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
static double mono(void) { return clk(CLOCK_MONOTONIC); }
static double boot(void) { return clk(CLOCK_BOOTTIME); }

static void slog(const char *fmt, ...)
{
    pthread_mutex_lock(&log_mu);
    if (logf_) {
        time_t t = time(NULL);
        char ts[32];
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
        fprintf(logf_, "%s [m=%.1f b=%.1f] ", ts, mono(), boot());
        va_list ap;
        va_start(ap, fmt);
        vfprintf(logf_, fmt, ap);
        va_end(ap);
        fputc('\n', logf_);
        fflush(logf_);
    }
    pthread_mutex_unlock(&log_mu);
}

static void say(const char *fmt, ...)
{
    size_t used = strlen(screen);
    if (used >= sizeof screen - 2) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(screen + used, sizeof screen - used, fmt, ap);
    va_end(ap);
    strncat(screen, "\n", sizeof screen - strlen(screen) - 1);
}

/* replace the status text */
static void set_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof status, fmt, ap);
    va_end(ap);
}

static void now_hms(char *buf, size_t n)
{
    time_t t = time(NULL);
    strftime(buf, n, "%H:%M:%S", localtime(&t));
}

static void draw_text(int full)
{
    ClearScreen();
    SetFont(font, BLACK);
    int w = ScreenWidth() - 40, h = ScreenHeight();
    DrawTextRect(20, 20, w, 330, screen, ALIGN_LEFT | VALIGN_TOP);
    DrawLine(20, 355, 20 + w, 355, BLACK);
    DrawTextRect(20, 370, w, h - 450, status, ALIGN_LEFT | VALIGN_TOP);
    DrawTextRect(20, h - 70, w, 50, "Menu = experiments / stop / exit", ALIGN_LEFT | VALIGN_TOP);
    if (full) FullUpdate();
    else PartialUpdate(0, 0, ScreenWidth(), h);
}

static void draw(void) { draw_text(1); }

static void refresh(void)
{
    if (mode == 0) draw_text(0);
}

/* ---- config ---------------------------------------------------------------- */

static void read_cfg(void)
{
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) { slog("cfg %s missing, using %s", CFG_PATH, server_url); return; }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "server_url", 10) != 0) continue;
        p = strchr(p, '=');
        if (!p) continue;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        size_t n = strcspn(p, " \t\r\n#");
        if (n == 0 || n >= sizeof server_url) continue;
        memcpy(server_url, p, n);
        server_url[n] = 0;
        while (n > 0 && server_url[n - 1] == '/') server_url[--n] = 0;
    }
    fclose(f);
    slog("cfg server_url=%s", server_url);
}

/* ---- network helpers ------------------------------------------------------- */

#ifndef SPIKE_NO_CURL
typedef struct { char buf[512]; size_t len; } body_t;

static size_t on_body(char *p, size_t sz, size_t nm, void *ud)
{
    body_t *b = ud;
    size_t n = sz * nm, room = sizeof b->buf - 1 - b->len;
    memcpy(b->buf + b->len, p, n < room ? n : room);
    b->len += n < room ? n : room;
    b->buf[b->len] = 0;
    return n;
}
#endif

/* GET <server>/api/health. Returns 1 on HTTP 200. *ms = elapsed. */
static int health_get(long timeout_s, double *ms, long *http, char *err, size_t errn)
{
    double t0 = mono();
    *http = 0;
#ifdef SPIKE_NO_CURL
    (void)timeout_s;
    snprintf(err, errn, "curl not built in");
    *ms = 0;
    return 0;
#else
    char url[300];
    snprintf(url, sizeof url, "%s/api/health", server_url);
    CURL *c = curl_easy_init();
    if (!c) { snprintf(err, errn, "curl_easy_init failed"); *ms = 0; return 0; }
    body_t b = { .len = 0 };
    b.buf[0] = 0;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, timeout_s);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_s + 5);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FORBID_REUSE, 1L);
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, http);
    curl_easy_cleanup(c);
    *ms = (mono() - t0) * 1000;
    snprintf(err, errn, "rc=%d %s", rc, curl_easy_strerror(rc));
    return rc == CURLE_OK && *http == 200;
#endif
}

static int net_state(void) { return p_get_net_state ? p_get_net_state() : -99; }
static int net_err(void) { return p_last_net_error ? p_last_net_error() : -99; }
static int net_up(void) { return (QueryNetwork() & NET_CONNECTED) != 0; }

/* WiFiPower(1) + NetConnectSilent (or NetConnect); logs and returns the rc */
static int wifi_connect(const char *who, double *ms)
{
    double t0 = mono();
    int wp = WiFiPower(1);
    double t1 = mono();
    int rc = p_net_connect_silent ? p_net_connect_silent(NULL) : NetConnect(NULL);
    double t2 = mono();
    *ms = (t2 - t0) * 1000;
    slog("%s connect: WiFiPower(1)=%d in %.0f ms, %s(NULL)=%d in %.0f ms, total %.0f ms, "
         "QueryNetwork=0x%x GetNetState=%d LastNetError=%d", who, wp, (t1 - t0) * 1000,
         p_net_connect_silent ? "NetConnectSilent" : "NetConnect", rc, (t2 - t1) * 1000,
         *ms, QueryNetwork(), net_state(), net_err());
    return rc;
}

/* NetDisconnect + WiFiPower(0); logs */
static void wifi_off(const char *who)
{
    double t0 = mono();
    int nd = p_net_disconnect ? p_net_disconnect() : -99;
    double t1 = mono();
    int wp = WiFiPower(0);
    double t2 = mono();
    slog("%s off: NetDisconnect=%d in %.0f ms, WiFiPower(0)=%d in %.0f ms, QueryNetwork=0x%x "
         "GetNetState=%d", who, nd, (t1 - t0) * 1000, wp, (t2 - t1) * 1000, QueryNetwork(),
         net_state());
}

/* ---- power_supply ---------------------------------------------------------- */

static char bat_dir[256];   /* the power_supply dir with current/voltage, or "" */

static int read_line(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return -errno;
    size_t r = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[r] = 0;
    for (size_t i = 0; i < r; i++)
        if (buf[i] == '\n') buf[i] = (i + 1 < r) ? ' ' : 0;
    return (int)r;
}

static long read_long(const char *dir, const char *name, int *ok)
{
    char path[512], buf[64];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    *ok = read_line(path, buf, sizeof buf) > 0;
    return *ok ? strtol(buf, NULL, 10) : 0;
}

static void find_bat_dir(void)
{
    DIR *d = opendir(PS_DIR);
    if (!d) { slog("power_supply: %s: %s", PS_DIR, strerror(errno)); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char dir[256], path[512], type[64] = "";
        snprintf(dir, sizeof dir, "%s/%s", PS_DIR, e->d_name);
        snprintf(path, sizeof path, "%s/type", dir);
        read_line(path, type, sizeof type);
        snprintf(path, sizeof path, "%s/current_now", dir);
        int has_cur = access(path, R_OK) == 0;
        slog("power_supply: %s type=%s current_now=%s", e->d_name, type, has_cur ? "yes" : "no");
        if (has_cur && (!bat_dir[0] || strcmp(type, "Battery") == 0))
            snprintf(bat_dir, sizeof bat_dir, "%s", dir);
    }
    closedir(d);
    slog("power_supply: using %s", bat_dir[0] ? bat_dir : "(none with current_now)");
}

typedef struct { int ok; long ua, uv, cap; } pwr_t;

static pwr_t pwr_sample(void)
{
    pwr_t p = { 0, 0, 0, -1 };
    if (!bat_dir[0]) return p;
    int a, b, c;
    p.ua = read_long(bat_dir, "current_now", &a);
    p.uv = read_long(bat_dir, "voltage_now", &b);
    p.cap = read_long(bat_dir, "capacity", &c);
    if (!c) p.cap = -1;
    p.ok = a;
    return p;
}

static const char *pwr_str(pwr_t p, char *buf, size_t n)
{
    if (!p.ok) snprintf(buf, n, "pwr n/a");
    else snprintf(buf, n, "pwr cur=%ld uA volt=%ld uV cap=%ld%%", p.ua, p.uv, p.cap);
    return buf;
}

/* ---- cond var watcher thread (E2 d) ----------------------------------------- */

static pthread_t cv_thread;
static int cv_started;
static pthread_mutex_t cv_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static int cv_stop, cv_verbose;

/* Waits 10 s at a time on a CLOCK_MONOTONIC cond var, as net.c does, and logs
 * how much MONOTONIC and BOOTTIME moved: a suspend shows as boot >> mono. */
static void *cv_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&cv_mu);
    while (!cv_stop) {
        double m0 = mono(), b0 = boot();
        struct timespec dl;
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_sec += 10;
        int rc = 0;
        while (!cv_stop && rc != ETIMEDOUT)
            rc = pthread_cond_timedwait(&cv, &cv_mu, &dl);
        double dm = mono() - m0, db = boot() - b0;
        if (cv_stop) break;
        if (cv_verbose || dm > 11 || db > 11)
            slog("cv: 10 s wait returned after mono +%.1f s, boot +%.1f s%s", dm, db,
                 db - dm > 1 ? "  <- suspended during the wait" : "");
    }
    pthread_mutex_unlock(&cv_mu);
    return NULL;
}

static void cv_start(void)
{
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&cv, &ca);
    pthread_condattr_destroy(&ca);
    cv_started = pthread_create(&cv_thread, NULL, cv_main, NULL) == 0;
    slog("cv thread %s", cv_started ? "started" : "failed to start");
}

static void cv_set_verbose(int v)
{
    pthread_mutex_lock(&cv_mu);
    cv_verbose = v;
    pthread_mutex_unlock(&cv_mu);
}

static void cv_join(void)
{
    if (!cv_started) return;
    pthread_mutex_lock(&cv_mu);
    cv_stop = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&cv_mu);
    pthread_join(cv_thread, NULL);
    cv_started = 0;
}

/* ---- experiments ------------------------------------------------------------- */

enum { EXP_NONE, EXP_E1, EXP_E2, EXP_E3, EXP_E4 };
static int exp_cur = EXP_NONE;
static int no_ping;   /* heartbeat skips NetMgrPing (E2 sleep phase, E4) */

static void heartbeat(void);
static void e1_off_phase(void);
static void e1_on_phase(void);
static void e2_cycle(void);
static void e2_sleep(void);
static void e2_wake(void);
static void e2_after_wake(void);
static void e3_step(void);
static void e4_step(void);

static void clear_exp_timers(void)
{
    ClearTimer(e1_off_phase);
    ClearTimer(e1_on_phase);
    ClearTimer(e2_cycle);
    ClearTimer(e2_sleep);
    ClearTimer(e2_wake);
    ClearTimer(e2_after_wake);
    ClearTimer(e3_step);
    ClearTimer(e4_step);
}

/* stop any experiment; back to awake, Wi-Fi on, heartbeat running */
static void exp_stop(const char *why)
{
    if (exp_cur == EXP_NONE) return;
    clear_exp_timers();
    slog("experiment E%d stopped (%s)", exp_cur, why);
    exp_cur = EXP_NONE;
    no_ping = 0;
    cv_set_verbose(0);
    iv_sleepmode(0);
    SetAutoPowerOff(0);
    if (!net_up()) {
        double ms;
        wifi_connect("stop", &ms);
    }
    SetWeakTimer("spk_tick", heartbeat, TICK_MS);
}

/* -- E1: Wi-Fi off/on cycles -- */

static struct {
    int n, i, off_s;
    int ok, conn_fail, get_fail;
    double conn_min, conn_max, conn_sum;    /* connect ms, successful connects */
    double up_min, up_max, up_sum;          /* WiFiPower(1) .. first 200, ok cycles */
    double off_t0;
    char last[256];
} e1;

static void e1_summary(const char *tag)
{
    int c = e1.i - e1.conn_fail;
    slog("%s cycles=%d ok=%d connect_fail=%d get_fail=%d off=%d s | connect ms min/avg/max "
         "%.0f/%.0f/%.0f | on->200 ms min/avg/max %.0f/%.0f/%.0f", tag, e1.i, e1.ok,
         e1.conn_fail, e1.get_fail, e1.off_s, c ? e1.conn_min : 0, c ? e1.conn_sum / c : 0,
         c ? e1.conn_max : 0, e1.ok ? e1.up_min : 0, e1.ok ? e1.up_sum / e1.ok : 0,
         e1.ok ? e1.up_max : 0);
}

static void e1_show(const char *phase)
{
    char hms[16];
    now_hms(hms, sizeof hms);
    int c = e1.i - e1.conn_fail;
    set_status("E1 Wi-Fi off/on, %d s off\ncycle %d/%d  %s (%s)\nok %d  connect fail %d  GET fail %d\n"
               "connect avg %.1f s  max %.1f s\non->200 avg %.1f s  max %.1f s\nlast: %s",
               e1.off_s, e1.i, e1.n, phase, hms, e1.ok, e1.conn_fail, e1.get_fail,
               c ? e1.conn_sum / c / 1000 : 0, c ? e1.conn_max / 1000 : 0,
               e1.ok ? e1.up_sum / e1.ok / 1000 : 0, e1.ok ? e1.up_max / 1000 : 0, e1.last);
    refresh();
}

static void e1_off_phase(void)
{
    wifi_off("E1");
    e1.off_t0 = mono();
    e1_show("Wi-Fi OFF");
    SetWeakTimer("spk_e1", e1_on_phase, e1.off_s * 1000);
}

static void e1_on_phase(void)
{
    char pb[96];
    e1.i++;
    slog("E1 cycle %d/%d: Wi-Fi was off %.1f s, QueryNetwork=0x%x, %s", e1.i, e1.n,
         mono() - e1.off_t0, QueryNetwork(), pwr_str(pwr_sample(), pb, sizeof pb));
    e1_show("connecting...");
    double t0 = mono(), cms;
    int rc = wifi_connect("E1", &cms);
    int ok = 0, tries = 0;
    long http = 0;
    double gms = 0;
    char err[96] = "";
    if (rc == 0 || net_up()) {
        e1.conn_min = (e1.i - e1.conn_fail == 1 || cms < e1.conn_min) ? cms : e1.conn_min;
        if (cms > e1.conn_max) e1.conn_max = cms;
        e1.conn_sum += cms;
        for (tries = 1; tries <= 3 && !ok; tries++) {
            ok = health_get(5, &gms, &http, err, sizeof err);
            slog("E1 cycle %d GET try %d: %s http=%ld in %.0f ms", e1.i, tries, err, http, gms);
            if (!ok && tries < 3) sleep(1);
        }
        tries--;
        if (ok) {
            double up = (mono() - t0) * 1000;
            if (e1.ok == 0 || up < e1.up_min) e1.up_min = up;
            if (up > e1.up_max) e1.up_max = up;
            e1.up_sum += up;
            e1.ok++;
        } else {
            e1.get_fail++;
        }
    } else {
        e1.conn_fail++;
    }
    snprintf(e1.last, sizeof e1.last, "connect rc=%d %.1f s, GET %s (%d tries)", rc, cms / 1000,
             ok ? "200" : "FAIL", tries);
    slog("E1 cycle %d/%d %s: connect_rc=%d connect_ms=%.0f get_tries=%d http=%ld total_ms=%.0f %s",
         e1.i, e1.n, ok ? "OK" : "FAIL", rc, cms, tries, http, (mono() - t0) * 1000,
         pwr_str(pwr_sample(), pb, sizeof pb));
    if (e1.i % 10 == 0) e1_summary("E1 summary");
    if (e1.i >= e1.n) {
        e1_summary("E1 RESULT");
        e1_show("DONE");
        exp_stop("E1 done");
        return;
    }
    e1_show("Wi-Fi on, next cycle in 3 s");
    SetWeakTimer("spk_e1", e1_off_phase, 3000);
}

static void e1_start(int off_s, int n)
{
    memset(&e1, 0, sizeof e1);
    e1.off_s = off_s;
    e1.n = n;
    exp_cur = EXP_E1;
    slog("E1 start: %d cycles, Wi-Fi off %d s each (NetDisconnect + WiFiPower(0))", n, off_s);
    e1_off_phase();
}

/* -- E2: suspend -- */

#define E2_SLEEP_MS  60000
#define E2_CYCLES    3
static const char *e2_names[4] = {
    "a: iv_sleepmode(1) + SetHardTimer",
    "b: iv_sleepmode(1) + SetHardTimer + ForcingSleep()",
    "c: SetHardTimer + GoSleep(ms, 0)",
    "d: SetHardTimer + GoSleep(ms, 1)",
};
static struct {
    int variant, last_variant, cycle;
    double w0, m0, b0;
    int woke, keys_while_asleep, shows_while_asleep;
    char results[4][200];
} e2;

static void e2_show(const char *what)
{
    char hms[16];
    now_hms(hms, sizeof hms);
    char res[900] = "";
    for (int v = 0; v < 4; v++)
        if (e2.results[v][0]) {
            strncat(res, e2.results[v], sizeof res - strlen(res) - 2);
            strncat(res, "\n", sizeof res - strlen(res) - 1);
        }
    set_status("E2 %s\ncycle %d/%d at %s:\n%s\n%s", e2_names[e2.variant], e2.cycle, E2_CYCLES,
               hms, what, res);
}

static void e2_cycle(void)
{
    e2.cycle++;
    e2.woke = 0;
    e2.m0 = 0;
    e2.keys_while_asleep = e2.shows_while_asleep = 0;
    e2_show("SLEEPING NOW for 60 s.\nWatch this screen: does a logo or sleep picture cover it?\n"
            "If nothing happens for 3 min, press the power button once.");
    mode = 0;
    draw();   /* full update, then give the panel 3 s before sleeping */
    SetWeakTimer("spk_e2", e2_sleep, 3000);
}

static void e2_sleep(void)
{
    char buf[64] = "";
    read_line("/sys/power/wakeup_count", buf, sizeof buf);
    slog("E2%c cycle %d/%d: sleeping %d ms; sleepmode=%d QueryNetwork=0x%x wakeup_count=%s",
         'a' + e2.variant, e2.cycle, E2_CYCLES, E2_SLEEP_MS, GetSleepmode(), QueryNetwork(), buf);
    ClearTimer(heartbeat);
    no_ping = 1;
    e2.w0 = (double)time(NULL);
    e2.m0 = mono();
    e2.b0 = boot();
    SetHardTimer("spk_e2_wake", e2_wake, E2_SLEEP_MS);
    if (e2.variant <= 1) {
        iv_sleepmode(1);
        if (e2.variant == 1) {
            if (p_forcing_sleep) { p_forcing_sleep(); slog("E2b ForcingSleep() returned"); }
            else slog("E2b ForcingSleep missing");
        }
        return;   /* back to the event loop; the firmware may suspend */
    }
    int deep = e2.variant == 3;
    if (!p_go_sleep) { slog("E2%c GoSleep missing", 'a' + e2.variant); return; }
    double m = mono(), b = boot();
    int rc = p_go_sleep(E2_SLEEP_MS, deep);
    slog("E2%c GoSleep(%d, %d)=%d returned after mono +%.1f s, boot +%.1f s", 'a' + e2.variant,
         E2_SLEEP_MS, deep, rc, mono() - m, boot() - b);
}

/* fired: 1 = the hard timer, 0 = an event long after the due time */
static void e2_woken(int fired)
{
    double dw = (double)time(NULL) - e2.w0, dm = mono() - e2.m0, db = boot() - e2.b0;
    iv_sleepmode(0);
    e2.woke = 1;
    char buf[64] = "";
    read_line("/sys/power/wakeup_count", buf, sizeof buf);
    double susp = db - dm;
    slog("E2%c cycle %d: %s: wall +%.0f s, mono +%.1f s, boot +%.1f s -> "
         "suspended ~%.1f s; late by %.1f s (boot); keys while asleep=%d EVT_SHOW while asleep=%d; "
         "wakeup_count=%s QueryNetwork=0x%x GetNetState=%d", 'a' + e2.variant, e2.cycle,
         fired ? "hard timer FIRED" : "hard timer did NOT fire, woken by an event", dw, dm,
         db, susp, db - E2_SLEEP_MS / 1000.0, e2.keys_while_asleep, e2.shows_while_asleep, buf,
         QueryNetwork(), net_state());
    snprintf(e2.results[e2.variant], sizeof e2.results[e2.variant],
             "%c%d: timer %s, boot +%.0f s, suspended %.0f s", 'a' + e2.variant, e2.cycle,
             fired ? "fired" : "NOT fired", db, susp);
    SetWeakTimer("spk_e2", e2_after_wake, 2000);
}

static void e2_wake(void) { e2_woken(1); }

static void e2_after_wake(void)
{
    char err[96], pb[96];
    long http;
    double gms, cms = 0;
    int was_up = net_up();
    int ok = health_get(5, &gms, &http, err, sizeof err);
    int reconnected = 0;
    if (!ok) {
        int rc = wifi_connect("E2 reconnect", &cms);
        reconnected = 1;
        ok = health_get(5, &gms, &http, err, sizeof err);
        slog("E2 reconnect rc=%d", rc);
    }
    slog("E2%c cycle %d net after wake: QueryNetwork connected=%d, GET %s http=%ld %.0f ms, %s "
         "(reconnect %.0f ms); %s", 'a' + e2.variant, e2.cycle, was_up, ok ? "ok" : "FAIL", http,
         gms, reconnected ? "needed reconnect" : "no reconnect needed", cms,
         pwr_str(pwr_sample(), pb, sizeof pb));
    size_t l = strlen(e2.results[e2.variant]);
    snprintf(e2.results[e2.variant] + l, sizeof e2.results[e2.variant] - l, ", wifi %s",
             was_up && !reconnected ? "kept" : (ok ? "reconnected" : "FAILED"));
    no_ping = 0;
    SetWeakTimer("spk_tick", heartbeat, TICK_MS);
    if (e2.cycle < E2_CYCLES) {
        e2_show("awake; next sleep in 10 s");
        refresh();
        SetWeakTimer("spk_e2", e2_cycle, 10000);
        return;
    }
    slog("E2 RESULT %s", e2.results[e2.variant]);
    if (e2.variant < e2.last_variant) {
        e2.variant++;
        e2.cycle = 0;
        e2_show("next variant in 10 s");
        refresh();
        slog("E2 next variant %s", e2_names[e2.variant]);
        SetWeakTimer("spk_e2", e2_cycle, 10000);
        return;
    }
    e2_show("DONE");
    refresh();
    exp_stop("E2 done");
}

static void e2_start(int first, int last)
{
    memset(&e2, 0, sizeof e2);
    e2.variant = first;
    e2.last_variant = last;
    exp_cur = EXP_E2;
    cv_set_verbose(1);
    char buf[128] = "";
    read_line("/sys/power/state", buf, sizeof buf);
    slog("E2 start: variants %c..%c, %d cycles of %d s; /sys/power/state=%s", 'a' + first,
         'a' + last, E2_CYCLES, E2_SLEEP_MS / 1000, buf);
    read_line("/sys/power/mem_sleep", buf, sizeof buf);
    slog("E2 /sys/power/mem_sleep=%s", buf);
    read_line("/sys/power/autosleep", buf, sizeof buf);
    slog("E2 /sys/power/autosleep=%s", buf);
    e2_cycle();
}

/* -- E3: power_supply -- */

static struct { int step; double sum[3]; int n[3]; long uv_sum[3]; } e3;

static void e3_dump(void)
{
    DIR *d = opendir(PS_DIR);
    if (!d) { slog("E3 %s: %s", PS_DIR, strerror(errno)); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char dir[256];
        snprintf(dir, sizeof dir, "%s/%s", PS_DIR, e->d_name);
        DIR *d2 = opendir(dir);
        if (!d2) { slog("E3 %s: %s", dir, strerror(errno)); continue; }
        struct dirent *f;
        while ((f = readdir(d2))) {
            if (f->d_name[0] == '.' || strcmp(f->d_name, "uevent") == 0) continue;
            char path[512], buf[200];
            struct stat st;
            snprintf(path, sizeof path, "%s/%s", dir, f->d_name);
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            int r = read_line(path, buf, sizeof buf);
            if (r < 0) slog("E3 %s/%s: (%s)", e->d_name, f->d_name, strerror(-r));
            else slog("E3 %s/%s = %s", e->d_name, f->d_name, buf);
        }
        closedir(d2);
    }
    closedir(d);
}

/* 12 samples 5 s apart per phase: 0 Wi-Fi on, 1 Wi-Fi off, 2 Wi-Fi on again */
static void e3_step(void)
{
    static const char *ph[3] = { "Wi-Fi on (idle)", "Wi-Fi off", "Wi-Fi on again" };
    int p = e3.step / 12;
    if (p >= 3) {
        char r[300];
        int len = 0;
        for (int i = 0; i < 3; i++)
            len += snprintf(r + len, sizeof r - len, "%s avg %.0f uA (%d samples, avg %ld uV); ",
                            ph[i], e3.n[i] ? e3.sum[i] / e3.n[i] : 0, e3.n[i],
                            e3.n[i] ? e3.uv_sum[i] / e3.n[i] : 0);
        slog("E3 RESULT current_now %s: %s", bat_dir[0] ? "present" : "MISSING", r);
        set_status("E3 done\n%s", bat_dir[0] ? r : "no current_now in " PS_DIR);
        refresh();
        exp_stop("E3 done");
        return;
    }
    if (e3.step == 12) wifi_off("E3");
    if (e3.step == 24) { double ms; wifi_connect("E3", &ms); }
    pwr_t s = pwr_sample();
    char pb[96];
    slog("E3 sample %d (%s): %s", e3.step % 12 + 1, ph[p], pwr_str(s, pb, sizeof pb));
    if (s.ok) { e3.sum[p] += s.ua; e3.uv_sum[p] += s.uv; e3.n[p]++; }
    set_status("E3 power_supply (%s)\n%s\nsample %d/36\n%s", bat_dir[0] ? bat_dir : "no current_now",
               ph[p], e3.step + 1, pb);
    refresh();
    e3.step++;
    SetWeakTimer("spk_e3", e3_step, 5000);
}

static void e3_start(void)
{
    memset(&e3, 0, sizeof e3);
    exp_cur = EXP_E3;
    slog("E3 start: dump of %s", PS_DIR);
    e3_dump();
    find_bat_dir();
    e3_step();
}

/* -- E4: Wi-Fi idle without NetMgrPing -- */

#define E4_MIN 60
static struct { int min, first_drop, drops, was_up; } e4;

static void e4_step(void)
{
    char pb[96], err[96];
    int up = net_up();
    if (!up && e4.was_up) {
        e4.drops++;
        if (e4.first_drop < 0) e4.first_drop = e4.min;
    }
    e4.was_up = up;
    slog("E4 minute %d/%d: connected=%d QueryNetwork=0x%x GetNetState=%d drops=%d %s", e4.min,
         E4_MIN, up, QueryNetwork(), net_state(), e4.drops, pwr_str(pwr_sample(), pb, sizeof pb));
    int get_ok = -1;
    if (e4.min == 30 || e4.min == E4_MIN) {
        long http;
        double ms;
        get_ok = health_get(5, &ms, &http, err, sizeof err);
        slog("E4 GET at minute %d: %s http=%ld %.0f ms", e4.min, err, http, ms);
    }
    set_status("E4 Wi-Fi idle, no NetMgrPing\nminute %d/%d\nconnected now: %s\ndrops: %d "
               "(first at minute %d)", e4.min, E4_MIN, up ? "yes" : "NO", e4.drops, e4.first_drop);
    refresh();
    if (e4.min >= E4_MIN) {
        slog("E4 RESULT Wi-Fi without NetMgrPing for %d min: %s (drops=%d, first drop at minute "
             "%d, final GET %s)", E4_MIN, e4.drops ? "DROPPED" : "stayed connected", e4.drops,
             e4.first_drop, get_ok == 1 ? "ok" : "FAIL");
        exp_stop("E4 done");
        return;
    }
    e4.min++;
    SetWeakTimer("spk_e4", e4_step, 60000);
}

static void e4_start(void)
{
    memset(&e4, 0, sizeof e4);
    e4.first_drop = -1;
    exp_cur = EXP_E4;
    no_ping = 1;
    if (!net_up()) { double ms; wifi_connect("E4", &ms); }
    e4.was_up = net_up();
    slog("E4 start: %d min, sleepmode 0, NetMgrPing off, no traffic except GETs at 30 and %d min",
         E4_MIN, E4_MIN);
    e4_step();
}

/* ---- bitmap test (Left/Right with no experiment) ----------------------------- */

#define BM_W 734
#define BM_H 860
#define BM_X 12
#define BM_Y 100
#define BM_MODES 5

/* Gray value of the test pattern at (x,y) in a w x h image:
 *  top half:     16 vertical bands, band n = n*17 (0 black left .. 255 white right)
 *  bottom half:  left third 1-px checker 0/255, middle third 2-px checker,
 *                right third smooth horizontal ramp 0..255
 *  overall:      black diagonal (1 px) TL->BR, white diagonal (3 px) TR->BL,
 *                1-px black frame */
static unsigned char pattern(int x, int y, int w, int h)
{
    if (x == 0 || y == 0 || x == w - 1 || y == h - 1) return 0;
    long d1 = (long)x * h - (long)y * w;            /* 0 on TL->BR */
    long d2 = (long)(w - 1 - x) * h - (long)y * w;  /* 0 on TR->BL */
    if (d1 >= -w / 2 && d1 <= w / 2) return 0;
    if (d2 >= -3 * w / 2 && d2 <= 3 * w / 2) return 255;
    if (y < h / 2) return (unsigned char)((x * 16 / w) * 17);
    int third = w / 3;
    if (x < third) return ((x + y) & 1) ? 255 : 0;
    if (x < 2 * third) return (((x >> 1) + (y >> 1)) & 1) ? 255 : 0;
    int rx = x - 2 * third, rw = w - 2 * third;
    return (unsigned char)(rx * 255 / (rw - 1));
}

static void log_bm(const char *what, const ibitmap *bm)
{
    if (!bm) { slog("bitmap %s: NULL", what); return; }
    slog("bitmap %s: width=%d height=%d depth=%d scanline=%d first bytes %02x %02x %02x %02x",
         what, bm->width, bm->height, bm->depth, bm->scanline,
         bm->data[0], bm->data[1], bm->data[2], bm->data[3]);
}

static ibitmap *make_bm8(int w, int h)
{
    ibitmap *bm = NewBitmap8(w, h);
    if (!bm) { slog("NewBitmap8(%d,%d) returned NULL", w, h); return NULL; }
    for (int y = 0; y < h; y++) {
        unsigned char *row = bm->data + (size_t)y * bm->scanline;
        for (int x = 0; x < w; x++) row[x] = pattern(x, y, w, h);
    }
    return bm;
}

/* 1bpp by hand: MSB = leftmost pixel, bit set = white */
static ibitmap *make_bm1(int w, int h)
{
    int sl = (w + 7) / 8;
    ibitmap *bm = calloc(1, sizeof(ibitmap) + (size_t)sl * h);
    if (!bm) { slog("calloc for 1bpp failed"); return NULL; }
    bm->width = w; bm->height = h; bm->depth = IMAGE_BW; bm->scanline = sl;
    for (int y = 0; y < h; y++) {
        unsigned char *row = bm->data + (size_t)y * sl;
        for (int x = 0; x < w; x++)
            if (pattern(x, y, w, h) >= 128) row[x >> 3] |= (unsigned char)(0x80 >> (x & 7));
    }
    return bm;
}

static void draw_bitmap_mode(void)
{
    static const char *names[BM_MODES] = {
        "info", "8bpp NewBitmap8 + DrawBitmap", "4bpp CopyBitmapDepth8To4 + DrawBitmap",
        "1bpp hand-built (MSB left, 1=white) + DrawBitmap", "8bpp 92x108 StretchBitmap to 734x860",
    };
    char label[256];
    icanvas *cv_ = GetCanvas();
    slog("---- bitmap mode %d: %s (screen %dx%d, canvas %s depth=%d scanline=%d, panel=%d)",
         mode, names[mode], ScreenWidth(), ScreenHeight(), cv_ ? "ok" : "NULL",
         cv_ ? cv_->depth : -1, cv_ ? cv_->scanline : -1, GetPanelType());

    ClearScreen();
    SetFont(font, BLACK);
    ibitmap *bm8 = NULL, *bm = NULL;
    const char *res = "ok";
    if (mode == 1) {
        bm = make_bm8(BM_W, BM_H);
        log_bm("8bpp", bm);
        if (bm) DrawBitmap(BM_X, BM_Y, bm); else res = "NewBitmap8 NULL";
    } else if (mode == 2) {
        bm8 = make_bm8(BM_W, BM_H);
        ibitmap *(*to4)(const ibitmap *) =
            (ibitmap *(*)(const ibitmap *))dlsym(RTLD_DEFAULT, "CopyBitmapDepth8To4");
        slog("CopyBitmapDepth8To4 %s", to4 ? "found" : "missing");
        if (!to4) res = "CopyBitmapDepth8To4 missing";
        else if (!bm8) res = "NewBitmap8 NULL";
        else {
            bm = to4(bm8);
            log_bm("4bpp", bm);
            if (bm) DrawBitmap(BM_X, BM_Y, bm); else res = "CopyBitmapDepth8To4 NULL";
        }
    } else if (mode == 3) {
        bm = make_bm1(BM_W, BM_H);
        log_bm("1bpp", bm);
        if (bm) DrawBitmap(BM_X, BM_Y, bm); else res = "alloc NULL";
    } else if (mode == 4) {
        bm = make_bm8(BM_W / 8, BM_H / 8);
        log_bm("8bpp small", bm);
        if (bm) StretchBitmap(BM_X, BM_Y, BM_W, BM_H, bm, 0); else res = "NewBitmap8 NULL";
    }
    snprintf(label, sizeof label, "%d/%d %s: %s\nbands 0 black (left) .. 15 white (right); Left/Right = switch",
             mode, BM_MODES - 1, names[mode], res);
    DrawTextRect(12, 10, ScreenWidth() - 24, BM_Y - 14, label, ALIGN_LEFT | VALIGN_TOP);
    FullUpdate();
    slog("bitmap mode %d drawn: %s", mode, res);
    free(bm);   /* ibitmaps are single malloc blocks */
    free(bm8);
}

/* ---- app ----------------------------------------------------------------------- */

static void show(void)
{
    if (GetPanelType() != PANEL_DISABLED) SetPanelType(PANEL_DISABLED);
    if (mode == 0) draw(); else draw_bitmap_mode();
}

static void screen_setup(void)
{
    slog("screen before: %dx%d panel=%d fb_offset=%d", ScreenWidth(), ScreenHeight(),
         GetPanelType(), PanelHeightFBOffset());
    SetPanelType(PANEL_DISABLED);
    slog("screen after PANEL_DISABLED: %dx%d panel=%d fb_offset=%d", ScreenWidth(), ScreenHeight(),
         GetPanelType(), PanelHeightFBOffset());
}

static double hb_m, hb_b;

static void heartbeat(void)
{
    ticks++;
    int ping = -999;
    if (p_netmgr_ping && !no_ping) ping = p_netmgr_ping();
    double m = mono(), b = boot();
    char pb[96];
    slog("tick %d QueryNetwork=0x%x GetNetState=%d battery=%d charging=%d NetMgrPing=%d "
         "gap mono +%.1f boot +%.1f%s %s", ticks, QueryNetwork(), net_state(), GetBatteryPower(),
         IsCharging(), ping, m - hb_m, b - hb_b, (b - hb_b) - (m - hb_m) > 1 ? " (suspended)" : "",
         pwr_str(pwr_sample(), pb, sizeof pb));
    hb_m = m;
    hb_b = b;
    SetWeakTimer("spk_tick", heartbeat, TICK_MS);
}

static void restore_and_exit(void)
{
    exp_stop("exit");
    ClearTimer(heartbeat);
    if (saved_sleepmode >= 0) iv_sleepmode(saved_sleepmode);
    SetAutoPowerOff(1);
    slog("exit: sleepmode restored to %d, autopoweroff on", saved_sleepmode);
    CloseApp();
}

enum { MI_E1_30 = 1, MI_E1_120, MI_E2_ALL, MI_E2A, MI_E2B, MI_E2C, MI_E2D, MI_E3, MI_E4,
       MI_STOP, MI_EXIT };

static imenu menu_items[] = {
    { ITEM_HEADER, 0, (char *)"pbspike experiments", NULL },
    { ITEM_ACTIVE, MI_E1_30, (char *)"E1 Wi-Fi off 30 s, 100 cycles (~70 min)", NULL },
    { ITEM_ACTIVE, MI_E1_120, (char *)"E1 Wi-Fi off 120 s, 30 cycles (~65 min)", NULL },
    { ITEM_ACTIVE, MI_E2_ALL, (char *)"E2 suspend, all variants a-d (~20 min)", NULL },
    { ITEM_ACTIVE, MI_E2A, (char *)"E2a sleepmode 1 + HardTimer", NULL },
    { ITEM_ACTIVE, MI_E2B, (char *)"E2b + ForcingSleep", NULL },
    { ITEM_ACTIVE, MI_E2C, (char *)"E2c GoSleep light", NULL },
    { ITEM_ACTIVE, MI_E2D, (char *)"E2d GoSleep deep", NULL },
    { ITEM_ACTIVE, MI_E3, (char *)"E3 power_supply + current (~3 min)", NULL },
    { ITEM_ACTIVE, MI_E4, (char *)"E4 Wi-Fi idle, no NetMgrPing (60 min)", NULL },
    { ITEM_ACTIVE, MI_STOP, (char *)"Stop experiment", NULL },
    { ITEM_ACTIVE, MI_EXIT, (char *)"Exit", NULL },
    { 0, 0, NULL, NULL }
};

static void menu_done(int index)
{
    slog("menu: %d", index);
    if (index >= MI_E1_30 && index <= MI_E4) {
        exp_stop("new experiment");
        mode = 0;
        draw();
    }
    switch (index) {
    case MI_E1_30:  e1_start(30, 100); break;
    case MI_E1_120: e1_start(120, 30); break;
    case MI_E2_ALL: e2_start(0, 3); break;
    case MI_E2A:    e2_start(0, 0); break;
    case MI_E2B:    e2_start(1, 1); break;
    case MI_E2C:    e2_start(2, 2); break;
    case MI_E2D:    e2_start(3, 3); break;
    case MI_E3:     e3_start(); break;
    case MI_E4:     e4_start(); break;
    case MI_STOP:   exp_stop("menu"); set_status("stopped"); refresh(); break;
    case MI_EXIT:   restore_and_exit(); break;
    default:        break;   /* cancelled */
    }
}

static void log_api(const char *name, void *p)
{
    slog("api %s: %s", name, p ? "found" : "MISSING");
    say("%s: %s", name, p ? "yes" : "MISSING");
}

static void on_init(void)
{
    mkdir(DATA_DIR, 0755);
    logf_ = fopen(LOG_PATH, "a");
    font = OpenFont(DEFAULTFONT, 22, 1);
    screen[0] = 0;
    status[0] = 0;
    hb_m = mono();
    hb_b = boot();
    slog("---- pbspike start (J6 power experiments)");
    screen_setup();

    const char *fw = GetSoftwareVersion();
    const char *model = GetDeviceModel();
    saved_sleepmode = GetSleepmode();
    slog("fw=%s model=%s sleepmode=%d", fw ? fw : "?", model ? model : "?", saved_sleepmode);
    say("pbspike  fw %s  model %s  sleepmode %d", fw ? fw : "?", model ? model : "?",
        saved_sleepmode);

    p_netmgr_ping = (int (*)(void))dlsym(RTLD_DEFAULT, "NetMgrPing");
    p_net_connect_silent = (int (*)(const char *))dlsym(RTLD_DEFAULT, "NetConnectSilent");
    p_net_disconnect = (int (*)(void))dlsym(RTLD_DEFAULT, "NetDisconnect");
    p_get_net_state = (int (*)(void))dlsym(RTLD_DEFAULT, "GetNetState");
    p_last_net_error = (int (*)(void))dlsym(RTLD_DEFAULT, "GetLastNetConnectionError");
    p_go_sleep = (int (*)(int, int))dlsym(RTLD_DEFAULT, "GoSleep");
    p_forcing_sleep = (void (*)(void))dlsym(RTLD_DEFAULT, "ForcingSleep");
    log_api("SetHardTimer", dlsym(RTLD_DEFAULT, "SetHardTimer"));
    log_api("GoSleep", (void *)p_go_sleep);
    log_api("ForcingSleep", (void *)p_forcing_sleep);
    log_api("NetDisconnect", (void *)p_net_disconnect);
    log_api("NetConnectSilent", (void *)p_net_connect_silent);
    log_api("NetMgrPing", (void *)p_netmgr_ping);
    log_api("GetNetState", (void *)p_get_net_state);
    slog("api BanSleep: %s, PostponeTimedPoweroff: %s, SetFlightMode: %s, QueryTimer: %s",
         dlsym(RTLD_DEFAULT, "BanSleep") ? "found" : "MISSING",
         dlsym(RTLD_DEFAULT, "PostponeTimedPoweroff") ? "found" : "MISSING",
         dlsym(RTLD_DEFAULT, "SetFlightMode") ? "found" : "MISSING",
         dlsym(RTLD_DEFAULT, "QueryTimer") ? "found" : "MISSING");
    find_bat_dir();
    say("power_supply current_now: %s", bat_dir[0] ? bat_dir : "MISSING");

    iv_sleepmode(0);
    SetAutoPowerOff(0);
    read_cfg();
    say("server: %s", server_url);
    set_status("connecting Wi-Fi...");
    draw();

    double cms;
    int rc = wifi_connect("init", &cms);
    char err[96];
    long http;
    double gms;
    int ok = health_get(10, &gms, &http, err, sizeof err);
    slog("init GET /api/health: %s http=%ld %.0f ms", err, http, gms);
    set_status("Wi-Fi connect rc=%d (%.1f s)\nGET /api/health: %s http=%ld\n\n"
               "Menu = choose an experiment.\nLog: " LOG_PATH, rc, cms / 1000,
               ok ? "ok" : err, http);
    draw();
    cv_start();
    SetWeakTimer("spk_tick", heartbeat, TICK_MS);
}

static int handler(int type, int par1, int par2)
{
    if (type != EVT_POINTERMOVE && type != EVT_POINTERDRAG && type != EVT_KEYREPEAT) {
        const char *n = iv_evttype(type);
        slog("evt %s (%d) %d %d", n ? n : "?", type, par1, par2);
    }
    /* any event while an E2 sleep is pending: count it, it may be what woke us */
    if (exp_cur == EXP_E2 && !e2.woke && e2.m0 > 0) {
        if (type == EVT_KEYPRESS) e2.keys_while_asleep++;
        if (type == EVT_SHOW) e2.shows_while_asleep++;
        /* backstop: the user pressed a key well after the due time */
        if ((type == EVT_KEYPRESS || type == EVT_SHOW || type == EVT_FOREGROUND) &&
            boot() - e2.b0 > E2_SLEEP_MS / 1000.0 + 20) {
            ClearTimer(e2_wake);
            e2_woken(0);
        }
    }
    switch (type) {
    case EVT_INIT:
        on_init();
        break;
    case EVT_SHOW:
        show();
        break;
    case EVT_KEYPRESS:
        if (par1 == IV_KEY_MENU) {
            OpenMenu(menu_items, MI_E1_30, ScreenWidth() / 4, 200, menu_done);
        } else if (exp_cur == EXP_NONE &&
                   (par1 == IV_KEY_RIGHT || par1 == IV_KEY_NEXT || par1 == IV_KEY_NEXT2)) {
            mode = (mode + 1) % BM_MODES;
            show();
        } else if (exp_cur == EXP_NONE &&
                   (par1 == IV_KEY_LEFT || par1 == IV_KEY_PREV || par1 == IV_KEY_PREV2)) {
            mode = (mode + BM_MODES - 1) % BM_MODES;
            show();
        }
        return 1;
    case EVT_EXIT:
        clear_exp_timers();
        cv_join();
        if (saved_sleepmode >= 0) iv_sleepmode(saved_sleepmode);
        SetAutoPowerOff(1);
        if (font) CloseFont(font);
        pthread_mutex_lock(&log_mu);
        if (logf_) fclose(logf_);
        logf_ = NULL;
        pthread_mutex_unlock(&log_mu);
        break;
    }
    return 0;
}

int main(void)
{
    InkViewMain(handler);
    return 0;
}
