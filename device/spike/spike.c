/* pbspike: one-screen probe for the PB627 risks behind pbmonitor.
 * Logs firmware/model/sleep mode and NetMgrPing availability, keeps the
 * device awake, brings up Wi-Fi, does one HTTP GET of <server_url>/api/health
 * and then logs a heartbeat every 30 s. Menu key = stay, any other key = exit.
 * Log: /mnt/ext1/pbmonitor/spike.log
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <inkview.h>
#ifndef SPIKE_NO_CURL
#include <curl/curl.h>
#endif

#define DATA_DIR  "/mnt/ext1/pbmonitor"
#define LOG_PATH  DATA_DIR "/spike.log"
#define CFG_PATH  DATA_DIR "/pbmonitor.cfg"
#define TICK_MS   30000

static FILE *logf_;
static ifont *font;
static int saved_sleepmode = -1;
static int ticks;
static int (*netmgr_ping)(void);   /* real signature unknown; called with no args */
static char server_url[256] = "http://192.168.1.10:8080";
static char screen[2048];

static void slog(const char *fmt, ...)
{
    if (!logf_) return;
    time_t t = time(NULL);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
    fprintf(logf_, "%s ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(logf_, fmt, ap);
    va_end(ap);
    fputc('\n', logf_);
    fflush(logf_);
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

static void draw(void)
{
    ClearScreen();
    SetFont(font, BLACK);
    DrawTextRect(20, 20, ScreenWidth() - 40, ScreenHeight() - 40, screen, ALIGN_LEFT | VALIGN_TOP);
    FullUpdate();
}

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

static void health_check(void)
{
#ifdef SPIKE_NO_CURL
    slog("curl: not built in (no libcurl in sysroot)");
    say("curl: NOT AVAILABLE in this build");
#else
    char url[300];
    snprintf(url, sizeof url, "%s/api/health", server_url);
    say("GET %s ...", url);
    draw();
    CURL *c = curl_easy_init();
    if (!c) { slog("curl_easy_init failed"); say("curl_easy_init failed"); return; }
    body_t b = { .len = 0 };
    b.buf[0] = 0;
    long code = 0;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    slog("curl %s rc=%d (%s) http=%ld body=%s", curl_version(), rc, curl_easy_strerror(rc), code, b.buf);
    say("curl rc=%d (%s) http=%ld", rc, curl_easy_strerror(rc), code);
    say("body: %.200s", b.buf);
#endif
}

static void tick(void)
{
    ticks++;
    int net = QueryNetwork();
    int bat = GetBatteryPower();
    int ping = -999;
    if (netmgr_ping) ping = netmgr_ping();
    slog("tick %d QueryNetwork=0x%x battery=%d NetMgrPing=%d", ticks, net, bat, ping);
    SetWeakTimer("pbspike_tick", tick, TICK_MS);
}

static void restore_and_exit(void)
{
    ClearTimer(tick);
    if (saved_sleepmode >= 0) iv_sleepmode(saved_sleepmode);
    SetAutoPowerOff(1);
    slog("exit: sleepmode restored to %d, autopoweroff on", saved_sleepmode);
    CloseApp();
}

static void on_init(void)
{
    mkdir(DATA_DIR, 0755);
    logf_ = fopen(LOG_PATH, "a");
    font = OpenFont(DEFAULTFONT, 24, 1);
    screen[0] = 0;

    const char *fw = GetSoftwareVersion();
    const char *model = GetDeviceModel();
    saved_sleepmode = GetSleepmode();
    netmgr_ping = (int (*)(void))dlsym(RTLD_DEFAULT, "NetMgrPing");
    slog("---- pbspike start");
    slog("fw=%s model=%s sleepmode=%d NetMgrPing=%s", fw ? fw : "?", model ? model : "?",
         saved_sleepmode, netmgr_ping ? "found" : "missing");
    say("pbspike  (Menu = stay, other key = exit)");
    say("fw: %s", fw ? fw : "?");
    say("model: %s", model ? model : "?");
    say("sleepmode: %d", saved_sleepmode);
    say("NetMgrPing: %s", netmgr_ping ? "found" : "missing");

    iv_sleepmode(0);
    SetAutoPowerOff(0);
    read_cfg();
    say("server_url: %s", server_url);
    draw();

    int wp = WiFiPower(1);
    int nc = NetConnect(NULL);
    slog("WiFiPower(1)=%d NetConnect(NULL)=%d QueryNetwork=0x%x", wp, nc, QueryNetwork());
    say("WiFiPower=%d NetConnect=%d QueryNetwork=0x%x", wp, nc, QueryNetwork());

    health_check();
    say("heartbeat every %d s -> %s", TICK_MS / 1000, LOG_PATH);
    draw();
    SetWeakTimer("pbspike_tick", tick, TICK_MS);
}

static int handler(int type, int par1, int par2)
{
    (void)par2;
    switch (type) {
    case EVT_INIT:
        on_init();
        break;
    case EVT_SHOW:
        draw();
        break;
    case EVT_KEYPRESS:
        slog("EVT_KEYPRESS code=%d", par1);
        if (par1 != IV_KEY_MENU) restore_and_exit();
        return 1;
    case EVT_EXIT:
        slog("EVT_EXIT");
        if (saved_sleepmode >= 0) iv_sleepmode(saved_sleepmode);
        SetAutoPowerOff(1);
        if (font) CloseFont(font);
        if (logf_) fclose(logf_);
        logf_ = NULL;
        break;
    }
    return 0;
}

int main(void)
{
    InkViewMain(handler);
    return 0;
}
