/* pbspike: one-screen probe for the PB627 risks behind pbmonitor.
 * Logs firmware/model/sleep mode and NetMgrPing availability, keeps the
 * device awake, brings up Wi-Fi, does one HTTP GET of <server_url>/api/health
 * and then logs a heartbeat every 30 s.
 * Bitmap test: Right/Next = next screen, Left/Prev = previous screen (wrap):
 *   0 info text, 1 8bpp NewBitmap8, 2 4bpp (CopyBitmapDepth8To4),
 *   3 1bpp (hand-built), 4 StretchBitmap of a 1/8-size 8bpp image.
 * Each bitmap is 734x860 at (12,100), then FullUpdate. Menu = stay,
 * any other key = exit.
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
static int mode;   /* 0 = info text, 1..BM_MODES-1 = bitmap tests */

#define BM_W 734
#define BM_H 860
#define BM_X 12
#define BM_Y 100
#define BM_MODES 5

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

/* ---- bitmap test --------------------------------------------------------- */

/* Gray value of the test pattern at (x,y) in a w x h image:
 *  top half:     16 vertical bands, band n = n*17 (0 black left .. 255 white right)
 *  bottom half:  left third 1-px checker 0/255, middle third 2-px checker,
 *                right third smooth horizontal ramp 0..255
 *  overall:      black diagonal (1 px) TL->BR, white diagonal (3 px) TR->BL,
 *                1-px black frame */
static unsigned char pattern(int x, int y, int w, int h)
{
    if (x == 0 || y == 0 || x == w - 1 || y == h - 1) return 0;
    /* diagonals: compare x*h with y*w to stay integer */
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

/* 1bpp by hand: MSB = leftmost pixel, bit set = white (a guess; the screen shows
 * whether it is right: if inverted, the top-left frame/black diagonal turn white). */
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
    icanvas *cv = GetCanvas();
    slog("---- bitmap mode %d: %s (screen %dx%d, canvas %s depth=%d scanline=%d, panel=%d)",
         mode, names[mode], ScreenWidth(), ScreenHeight(), cv ? "ok" : "NULL",
         cv ? cv->depth : -1, cv ? cv->scanline : -1, GetPanelType());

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
    screen_setup();

    const char *fw = GetSoftwareVersion();
    const char *model = GetDeviceModel();
    saved_sleepmode = GetSleepmode();
    netmgr_ping = (int (*)(void))dlsym(RTLD_DEFAULT, "NetMgrPing");
    slog("---- pbspike start");
    slog("fw=%s model=%s sleepmode=%d NetMgrPing=%s", fw ? fw : "?", model ? model : "?",
         saved_sleepmode, netmgr_ping ? "found" : "missing");
    say("pbspike  (Right/Left = bitmap tests, Menu = stay, other key = exit)");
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
        show();
        break;
    case EVT_KEYPRESS:
        slog("EVT_KEYPRESS code=%d (0x%x)", par1, par1);
        if (par1 == IV_KEY_RIGHT || par1 == IV_KEY_NEXT || par1 == IV_KEY_NEXT2) {
            mode = (mode + 1) % BM_MODES;
            show();
        } else if (par1 == IV_KEY_LEFT || par1 == IV_KEY_PREV || par1 == IV_KEY_PREV2) {
            mode = (mode + BM_MODES - 1) % BM_MODES;
            show();
        } else if (par1 != IV_KEY_MENU) {
            restore_and_exit();
        }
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
